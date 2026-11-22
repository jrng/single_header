// sh_http_server.h - MIT License
// See end of file for full license

#ifndef __SH_HTTP_SERVER_INCLUDE__
#define __SH_HTTP_SERVER_INCLUDE__

#  ifndef __SH_HASH_INCLUDE__
#    error "sh_http_server.h requires sh_hash.h to be included first"
#  endif

#  ifndef __SH_BASE64_INCLUDE__
#    error "sh_http_server.h requires sh_base64.h to be included first"
#  endif

#  ifndef __SH_STRING_BUILDER_INCLUDE__
#    error "sh_http_server.h requires sh_string_builder.h to be included first"
#  endif

#  include <stdio.h> // TODO: remove

#  if SH_PLATFORM_WINDOWS

// winsock2.h gets included in sh_base.h. See sh_base.h for details.

#    if !defined(__MINGW32__)
#      pragma comment(lib, "Ws2_32")
#    endif

#  elif SH_PLATFORM_UNIX

#    include <poll.h>
#    include <errno.h>
#    include <fcntl.h>
#    include <unistd.h>
#    include <netinet/in.h>
#    include <sys/socket.h>

#  endif

#  if defined(SH_STATIC) || defined(SH_HTTP_SERVER_STATIC)
#    define SH_HTTP_SERVER_DEF static
#  else
#    define SH_HTTP_SERVER_DEF extern
#  endif

typedef enum
{
    SH_HTTP_PROTOCOL_VERSION_1_0 = 0,
    SH_HTTP_PROTOCOL_VERSION_1_1 = 1,
} ShHttpProtocolVersion;

typedef enum
{
    SH_HTTP_REQUEST_METHOD_GET     = 0,
    SH_HTTP_REQUEST_METHOD_HEAD    = 1,
    SH_HTTP_REQUEST_METHOD_POST    = 2,
    SH_HTTP_REQUEST_METHOD_PUT     = 3,
    SH_HTTP_REQUEST_METHOD_DELETE  = 4,
    SH_HTTP_REQUEST_METHOD_CONNECT = 5,
    SH_HTTP_REQUEST_METHOD_OPTIONS = 6,
    SH_HTTP_REQUEST_METHOD_TRACE   = 7,
    SH_HTTP_REQUEST_METHOD_PATCH   = 8,
} ShHttpRequestMethod;

typedef enum
{
    SH_HTTP_PARSE_RESULT_COMPLETE          = 0,
    SH_HTTP_PARSE_RESULT_HEADER_INCOMPLETE = 1,
    SH_HTTP_PARSE_RESULT_BODY_INCOMPLETE   = 2,
    SH_HTTP_PARSE_RESULT_INVALID           = 3,
} ShHttpParseResult;

typedef struct
{
    ShString name;
    ShString value;
} ShHttpHeaderField;

typedef struct
{
    ShHttpRequestMethod method;
    ShString uri;
    ShHttpProtocolVersion protocol_version;

    ShHttpHeaderField *header_fields;
    ShString body;
} ShHttpRequest;

typedef struct
{
    ShString input_buffer;
    ShArena arena;
    usize output_cursor;
    ShStringBuilder output_builder;

    bool is_websocket;
    bool close_connection;
    bool is_waiting_for_request;

#  if SH_PLATFORM_UNIX
    int socket;
#  endif
} ShHttpClient;

typedef void (*ShHttpRequestCallback)(ShThreadContext *thread_context, void *user_data, ShHttpRequest request, ShStringBuilder *response);

typedef struct
{
    uint16_t client_count;
    uint16_t max_client_count;

    ShHttpClient *clients;

    void *allocation;
    ShAllocator allocator;

    void *user_data;
    ShHttpRequestCallback handle_request;

#  if SH_PLATFORM_UNIX
    int socket;
#  endif
} ShHttpServer;

// Creates an http server and starts listening to the given port.
SH_HTTP_SERVER_DEF bool sh_http_server_create(ShHttpServer *http_server, ShAllocator allocator, uint16_t port, uint16_t max_client_count, void *user_data, ShHttpRequestCallback handle_request);

SH_HTTP_SERVER_DEF void sh_http_server_iterate(ShThreadContext *thread_context, ShHttpServer *http_server, int32_t timeout_in_ms);

SH_HTTP_SERVER_DEF ShHttpParseResult sh_http_parse_request(ShHttpRequest *request, ShString request_string, usize *request_size);

// Stops and destroys the http server.
SH_HTTP_SERVER_DEF void sh_http_server_destroy(ShHttpServer *http_server);

#endif // __SH_HTTP_SERVER_INCLUDE__

#ifdef SH_HTTP_SERVER_IMPLEMENTATION

#  define INPUT_BUFFER_SIZE ShKiB(16)
#  define ARENA_CAPACITY ShKiB(256)

#  if SH_PLATFORM_UNIX

static inline bool
_sh_http_server_set_socket_non_blocking(int socket)
{
    int flags;

    if ((flags = fcntl(socket, F_GETFL, 0)) < 0)
    {
        return false;
    }

    flags |= O_NONBLOCK;

    if (fcntl(socket, F_SETFL, flags) != 0)
    {
        return false;
    }

    return true;
}

#  endif

SH_HTTP_SERVER_DEF bool
sh_http_server_create(ShHttpServer *http_server, ShAllocator allocator, uint16_t port, uint16_t max_client_count, void *user_data, ShHttpRequestCallback handle_request)
{
#  if SH_PLATFORM_WINDOWS
    WSADATA winsocket_data;

    if (WSAStartup(MAKEWORD(2, 2), &winsocket_data) != 0)
    {
        return false;
    }

    if ((LOBYTE(winsocket_data.wVersion) != 2) ||
        (HIBYTE(winsocket_data.wVersion) != 2))
    {
        WSACleanup();
        return false;
    }

    (void) port;
    assert(!"unimplemented");
#  elif SH_PLATFORM_UNIX
    http_server->socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);

    if (http_server->socket < 0)
    {
        return false;
    }

    if (!_sh_http_server_set_socket_non_blocking(http_server->socket))
    {
        close(http_server->socket);
        return false;
    }

    int option_value = 1;

    if (setsockopt(http_server->socket, SOL_SOCKET, SO_REUSEADDR, &option_value, sizeof(option_value)) != 0)
    {
        close(http_server->socket);
        return false;
    }

    struct sockaddr_in server_addr = { 0 };

    server_addr.sin_family      = AF_INET;
    server_addr.sin_port        = htons(port);
    server_addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(http_server->socket, (struct sockaddr *) &server_addr, sizeof(server_addr)) != 0)
    {
        close(http_server->socket);
        return false;
    }

    if (listen(http_server->socket, 8) != 0)
    {
        close(http_server->socket);
        return false;
    }
#  endif

    http_server->client_count = 0;
    http_server->max_client_count = max_client_count;
    http_server->user_data = user_data;
    http_server->handle_request = handle_request;

    usize clients_size       = max_client_count * sizeof(ShHttpClient);
    usize input_buffers_size = max_client_count * INPUT_BUFFER_SIZE;
    usize arenas_size        = max_client_count * ARENA_CAPACITY;

    usize total_size = clients_size + input_buffers_size + arenas_size;

    http_server->allocation = sh_alloc(allocator, total_size);
    http_server->allocator = allocator;

    uint8_t *ptr = (uint8_t *) http_server->allocation;

    http_server->clients = (ShHttpClient *) ptr;
    ptr += clients_size;

    for (uint16_t i = 0; i < http_server->max_client_count; i += 1)
    {
        ShHttpClient *client = http_server->clients + i;

        client->input_buffer.count = 0;
        client->input_buffer.data = ptr;
        ptr += INPUT_BUFFER_SIZE;

        sh_arena_init_with_memory(&client->arena, ptr, ARENA_CAPACITY);
        ptr += ARENA_CAPACITY;
    }

    return true;
}

SH_HTTP_SERVER_DEF void
sh_http_server_iterate(ShThreadContext *thread_context, ShHttpServer *http_server, int32_t timeout_in_ms)
{
    ShTemporaryMemory temp_memory = sh_begin_temporary_memory(thread_context, 0, NULL);

    uint16_t *clients_to_delete = NULL;
    sh_array_init(clients_to_delete, 4, temp_memory.allocator);

    uint16_t current_client_count = http_server->client_count;

#  if SH_PLATFORM_UNIX
    struct pollfd *sockets = sh_alloc_array(temp_memory.allocator, struct pollfd, current_client_count + 1);

    sockets[0].fd      = http_server->socket;
    sockets[0].events  = POLLIN;
    sockets[0].revents = 0;

    for (uint16_t i = 0; i < current_client_count; i += 1)
    {
        ShHttpClient *client = http_server->clients + i;

        sockets[i + 1].fd      = client->socket;
        sockets[i + 1].events  = client->is_waiting_for_request ? POLLIN : POLLOUT;
        sockets[i + 1].revents = 0;
    }

    int ret = poll(sockets, current_client_count + 1, timeout_in_ms);

    if (ret > 0)
    {
        if (sockets[0].revents & POLLIN)
        {
            struct sockaddr_in client_addr;
            socklen_t client_addr_len = sizeof(client_addr);

            int client_socket = accept(http_server->socket, (struct sockaddr *) &client_addr, &client_addr_len);

            if (client_socket >= 0)
            {
#    if defined(SO_NOSIGPIPE) && !defined(MSG_NOSIGNAL)
                int option_value = 1;
#    endif

                if (_sh_http_server_set_socket_non_blocking(client_socket) &&
#    if defined(SO_NOSIGPIPE) && !defined(MSG_NOSIGNAL)
                    !setsockopt(client_socket, SOL_SOCKET, SO_NOSIGPIPE, &option_value, sizeof(option_value)) &&
#    endif
                    (http_server->client_count < http_server->max_client_count))
                {
                    uint16_t client_index = http_server->client_count;
                    http_server->client_count += 1;

                    ShHttpClient *client = http_server->clients + client_index;

                    client->input_buffer.count = 0;
                    client->socket = client_socket;
                    client->is_websocket = false;
                    client->close_connection = true;
                    client->is_waiting_for_request = true;
                }
                else
                {
                    fprintf(stderr, "error: too many clients\n");
                    close(client_socket);
                }
            }
        }

        for (uint16_t i = 0; i < current_client_count; i += 1)
        {
            ShHttpClient *client = http_server->clients + i;

            if (sockets[i + 1].revents & POLLIN)
            {
                sh_arena_clear(&client->arena);

                bool handle_input_data = true;

                for (;;)
                {
                    if (client->input_buffer.count == INPUT_BUFFER_SIZE)
                    {
                        break;
                    }

                    ssize_t bytes_read = read(client->socket, client->input_buffer.data + client->input_buffer.count, INPUT_BUFFER_SIZE - client->input_buffer.count);

                    if (bytes_read < 0)
                    {
                        if ((errno != EAGAIN) && (errno != EWOULDBLOCK))
                        {
                            close(client->socket);
                            *sh_array_append(clients_to_delete) = i;
                            handle_input_data = false;
                        }

                        break;
                    }
                    else if (bytes_read == 0)
                    {
                        close(client->socket);
                        *sh_array_append(clients_to_delete) = i;
                        handle_input_data = false;

                        break;
                    }
                    else
                    {
                        client->input_buffer.count += bytes_read;
                    }
                }

                if (handle_input_data)
                {
                    ShAllocator allocator = sh_arena_get_allocator(&client->arena);

                    client->output_cursor = 0;
                    sh_string_builder_init(&client->output_builder, allocator);

                    ShHttpRequest request;
                    request.header_fields = NULL;
                    sh_array_init(request.header_fields, 16, allocator);

                    usize request_size = 0;

                    // TODO: This only ever handles one request. What if there was another request already read?
                    // We would not parse it as we are not getting new data the next time through this routine.

                    switch (sh_http_parse_request(&request, client->input_buffer, &request_size))
                    {
                        case SH_HTTP_PARSE_RESULT_COMPLETE:
                        {
                            if (request.protocol_version == SH_HTTP_PROTOCOL_VERSION_1_1)
                            {
                                client->close_connection = false;
                            }
                            else if (request.protocol_version == SH_HTTP_PROTOCOL_VERSION_1_0)
                            {
                                client->close_connection = true;
                            }

                            ShHttpHeaderField *connection_field = NULL;
                            ShHttpHeaderField *websocket_version_field = NULL;
                            ShHttpHeaderField *websocket_key_field = NULL;
                            ShHttpHeaderField *upgrade_field = NULL;

                            for (usize j = 0; j < sh_array_count(request.header_fields); j += 1)
                            {
                                ShHttpHeaderField *header_field = request.header_fields + j;

                                if (sh_string_equal_ascii_case_insensitive(header_field->name, ShStringLiteral("Connection")))
                                {
                                    connection_field = header_field;
                                }
                                else if (sh_string_equal_ascii_case_insensitive(header_field->name, ShStringLiteral("Sec-WebSocket-Version")))
                                {
                                    websocket_version_field = header_field;
                                }
                                else if (sh_string_equal_ascii_case_insensitive(header_field->name, ShStringLiteral("Sec-WebSocket-Key")))
                                {
                                    websocket_key_field = header_field;
                                }
                                else if (sh_string_equal_ascii_case_insensitive(header_field->name, ShStringLiteral("Upgrade")))
                                {
                                    upgrade_field = header_field;
                                }
                            }

                            if (connection_field)
                            {
                                ShString value = connection_field->value;

                                while (value.count)
                                {
                                    ShString val = sh_string_trim(sh_string_split_left_on_char(&value, ','));

                                    if (sh_string_equal(val, ShStringLiteral("close")))
                                    {
                                        client->close_connection = true;
                                    }
                                    else if (sh_string_equal(val, ShStringLiteral("keep-alive")))
                                    {
                                        client->close_connection = false;
                                    }
                                    else if (sh_string_equal(val, ShStringLiteral("Upgrade")))
                                    {
                                        // TODO: has to be GET and >=HTTP/1.1
                                        if (websocket_version_field && sh_string_equal(websocket_version_field->value, ShStringLiteral("13")) &&
                                            upgrade_field && sh_string_equal(upgrade_field->value, ShStringLiteral("websocket")) && websocket_key_field)
                                        {
                                            ShString websocket_key = websocket_key_field->value;
                                            ShString websocket_magic = ShStringLiteral("258EAFA5-E914-47DA-95CA-C5AB0DC85B11");

                                            ShString websocket_concat = sh_string_concat(thread_context, temp_memory.allocator, websocket_key, websocket_magic);
                                            ShSha1 websocket_sha1 = sh_hash_sha1(websocket_concat.count, websocket_concat.data);
                                            ShString websocket_accept = sh_base64_encode(temp_memory.allocator, ShArrayCount(websocket_sha1.hash), websocket_sha1.hash);

                                            sh_string_builder_append_string(&client->output_builder, ShStringLiteral("HTTP/1.1 101 Switching Protocols\r\n"));
                                            sh_string_builder_append_string(&client->output_builder, ShStringLiteral("Upgrade: websocket\r\n"));
                                            sh_string_builder_append_string(&client->output_builder, ShStringLiteral("Connection: Upgrade\r\n"));
                                            sh_string_builder_append_string(&client->output_builder, ShStringLiteral("Sec-WebSocket-Accept: "));
                                            sh_string_builder_append_string(&client->output_builder, websocket_accept);
                                            sh_string_builder_append_string(&client->output_builder, ShStringLiteral("\r\n"));
                                            sh_string_builder_append_string(&client->output_builder, ShStringLiteral("\r\n"));

                                            client->is_websocket = true;
                                        }
                                    }
                                }
                            }

                            if ((sh_string_builder_get_size(&client->output_builder) == 0) &&
                                http_server->handle_request)
                            {
                                http_server->handle_request(thread_context, http_server->user_data, request, &client->output_builder);
                            }

                            if (sh_string_builder_get_size(&client->output_builder) == 0)
                            {
                                ShString body = ShStringLiteral(
                                    "<!doctype html>\n"
                                    "<html>\n"
                                    "<head>\n"
                                    "  <title>500 Internal Server Error</title>\n"
                                    "</head>\n"
                                    "<body>\n"
                                    "  <h1>500 Internal Server Error</h1>\n"
                                    "  <p>There was no response generated. Maybe there is no callback registered for handling requests.</p>\n"
                                    "</body>\n"
                                    "</html>\n"
                                );

                                sh_string_builder_append_string(&client->output_builder, ShStringLiteral("HTTP/1.1 500 Internal Server Error\r\n"));
                                sh_string_builder_append_string(&client->output_builder, ShStringLiteral("Server: ShHttpServer\r\n"));
                                sh_string_builder_append_string(&client->output_builder, ShStringLiteral("Content-Type: text/html; charset=utf-8\r\n"));
                                sh_string_builder_append_formated(&client->output_builder, ShStringLiteral("Content-Length: %zu\r\n"), body.count);
                                sh_string_builder_append_string(&client->output_builder, ShStringLiteral("\r\n"));
                                sh_string_builder_append_string(&client->output_builder, body);
                            }

                            client->is_waiting_for_request = false;
                            sh_copy_memory(client->input_buffer.data, client->input_buffer.data + request_size, client->input_buffer.count - request_size);
                            client->input_buffer.count -= request_size;
                        } break;

                        case SH_HTTP_PARSE_RESULT_HEADER_INCOMPLETE:
                        {
                            if (client->input_buffer.count == INPUT_BUFFER_SIZE)
                            {
                                ShString body = ShStringLiteral(
                                    "<!doctype html>\n"
                                    "<html>\n"
                                    "<head>\n"
                                    "  <title>431 Request Header Fields Too Large</title>\n"
                                    "</head>\n"
                                    "<body>\n"
                                    "  <h1>431 Request Header Fields Too Large</h1>\n"
                                    "</body>\n"
                                    "</html>\n"
                                );

                                sh_string_builder_append_string(&client->output_builder, ShStringLiteral("HTTP/1.1 431 Request Header Fields Too Large\r\n"));
                                sh_string_builder_append_string(&client->output_builder, ShStringLiteral("Server: ShHttpServer\r\n"));
                                sh_string_builder_append_string(&client->output_builder, ShStringLiteral("Content-Type: text/html; charset=utf-8\r\n"));
                                sh_string_builder_append_formated(&client->output_builder, ShStringLiteral("Content-Length: %zu\r\n"), body.count);
                                sh_string_builder_append_string(&client->output_builder, ShStringLiteral("\r\n"));
                                sh_string_builder_append_string(&client->output_builder, body);

                                client->is_waiting_for_request = false;
                                client->input_buffer.count = 0;
                            }
                        } break;

                        case SH_HTTP_PARSE_RESULT_BODY_INCOMPLETE:
                        {
                            if (client->input_buffer.count == INPUT_BUFFER_SIZE)
                            {
                                ShString body = ShStringLiteral(
                                    "<!doctype html>\n"
                                    "<html>\n"
                                    "<head>\n"
                                    "  <title>413 Content Too Large</title>\n"
                                    "</head>\n"
                                    "<body>\n"
                                    "  <h1>413 Content Too Large</h1>\n"
                                    "</body>\n"
                                    "</html>\n"
                                );

                                sh_string_builder_append_string(&client->output_builder, ShStringLiteral("HTTP/1.1 413 Content Too Large\r\n"));
                                sh_string_builder_append_string(&client->output_builder, ShStringLiteral("Server: ShHttpServer\r\n"));
                                sh_string_builder_append_string(&client->output_builder, ShStringLiteral("Content-Type: text/html; charset=utf-8\r\n"));
                                sh_string_builder_append_formated(&client->output_builder, ShStringLiteral("Content-Length: %zu\r\n"), body.count);
                                sh_string_builder_append_string(&client->output_builder, ShStringLiteral("\r\n"));
                                sh_string_builder_append_string(&client->output_builder, body);

                                client->is_waiting_for_request = false;
                                client->input_buffer.count = 0;
                            }
                        } break;

                        case SH_HTTP_PARSE_RESULT_INVALID:
                        {
                            ShString body = ShStringLiteral(
                                "<!doctype html>\n"
                                "<html>\n"
                                "<head>\n"
                                "  <title>400 Bad Request</title>\n"
                                "</head>\n"
                                "<body>\n"
                                "  <h1>400 Bad Request</h1>\n"
                                "</body>\n"
                                "</html>\n"
                            );

                            sh_string_builder_append_string(&client->output_builder, ShStringLiteral("HTTP/1.1 400 Bad Request\r\n"));
                            sh_string_builder_append_string(&client->output_builder, ShStringLiteral("Server: ShHttpServer\r\n"));
                            sh_string_builder_append_string(&client->output_builder, ShStringLiteral("Content-Type: text/html; charset=utf-8\r\n"));
                            sh_string_builder_append_formated(&client->output_builder, ShStringLiteral("Content-Length: %zu\r\n"), body.count);
                            sh_string_builder_append_string(&client->output_builder, ShStringLiteral("\r\n"));
                            sh_string_builder_append_string(&client->output_builder, body);

                            client->is_waiting_for_request = false;
                            client->input_buffer.count = 0;
                        } break;
                    }
                }
            }
            else if (sockets[i + 1].revents & POLLOUT)
            {
                while (client->output_builder.first_buffer)
                {
                    ShStringBuffer *buffer = client->output_builder.first_buffer;

#    if defined(MSG_NOSIGNAL)
                    ssize_t bytes_written = send(client->socket, buffer->data + client->output_cursor, buffer->occupied - client->output_cursor, MSG_NOSIGNAL);
#    else
                    ssize_t bytes_written = send(client->socket, buffer->data + client->output_cursor, buffer->occupied - client->output_cursor, 0);
#    endif

                    if (bytes_written < 0)
                    {
                        if ((errno != EAGAIN) && (errno != EWOULDBLOCK))
                        {
                            close(client->socket);
                            *sh_array_append(clients_to_delete) = i;
                        }

                        break;
                    }
                    else
                    {
                        client->output_cursor += bytes_written;

                        if (client->output_cursor == buffer->occupied)
                        {
                            client->output_cursor = 0;
                            client->output_builder.first_buffer = buffer->next;
                        }
                    }
                }

                if (!client->output_builder.first_buffer)
                {
                    client->is_waiting_for_request = true;

                    if (client->close_connection)
                    {
                        close(client->socket);
                        *sh_array_append(clients_to_delete) = i;
                    }
                }
            }
            else if (sockets[i + 1].revents & (POLLERR | POLLHUP))
            {
                close(client->socket);
                *sh_array_append(clients_to_delete) = i;
            }
        }
    }
#  else
    (void) timeout_in_ms;
    (void) current_client_count;
    assert(!"unimplemented");
#  endif

    usize count = sh_array_count(clients_to_delete);

    for (usize i = 0; i < count; i += 1)
    {
        http_server->client_count -= 1;
        uint16_t index = clients_to_delete[i];

        if (index < http_server->client_count)
        {
            http_server->clients[index] = http_server->clients[http_server->client_count];
        }
    }

    sh_end_temporary_memory(temp_memory);
}

SH_HTTP_SERVER_DEF ShHttpParseResult
sh_http_parse_request(ShHttpRequest *request, ShString request_string, usize *request_size)
{
    ShString at = request_string;

    ShString request_line = sh_string_split_left(&at, ShStringLiteral("\r\n"));

    if ((request_line.data + request_line.count) == at.data)
    {
        return SH_HTTP_PARSE_RESULT_HEADER_INCOMPLETE;
    }

    ShString request_method = sh_string_split_left_on_char(&request_line, ' ');
    ShString request_uri = sh_string_split_left_on_char(&request_line, ' ');
    ShString protocol_version = request_line;

    request->method = SH_HTTP_REQUEST_METHOD_GET;
    request->uri = request_uri;

    if (sh_string_equal(request_method, ShStringLiteral("GET")))
    {
        request->method = SH_HTTP_REQUEST_METHOD_GET;
    }
    else if (sh_string_equal(request_method, ShStringLiteral("HEAD")))
    {
        request->method = SH_HTTP_REQUEST_METHOD_HEAD;
    }
    else if (sh_string_equal(request_method, ShStringLiteral("POST")))
    {
        request->method = SH_HTTP_REQUEST_METHOD_POST;
    }
    else if (sh_string_equal(request_method, ShStringLiteral("PUT")))
    {
        request->method = SH_HTTP_REQUEST_METHOD_PUT;
    }
    else if (sh_string_equal(request_method, ShStringLiteral("DELETE")))
    {
        request->method = SH_HTTP_REQUEST_METHOD_DELETE;
    }
    else if (sh_string_equal(request_method, ShStringLiteral("CONNECT")))
    {
        request->method = SH_HTTP_REQUEST_METHOD_CONNECT;
    }
    else if (sh_string_equal(request_method, ShStringLiteral("OPTIONS")))
    {
        request->method = SH_HTTP_REQUEST_METHOD_OPTIONS;
    }
    else if (sh_string_equal(request_method, ShStringLiteral("TRACE")))
    {
        request->method = SH_HTTP_REQUEST_METHOD_TRACE;
    }
    else if (sh_string_equal(request_method, ShStringLiteral("PATCH")))
    {
        request->method = SH_HTTP_REQUEST_METHOD_PATCH;
    }
    else
    {
        return SH_HTTP_PARSE_RESULT_INVALID;
    }

    request->protocol_version = SH_HTTP_PROTOCOL_VERSION_1_1;

    if (sh_string_equal(protocol_version, ShStringLiteral("HTTP/1.1")))
    {
        request->protocol_version = SH_HTTP_PROTOCOL_VERSION_1_1;
    }
    else if (sh_string_equal(protocol_version, ShStringLiteral("HTTP/1.0")))
    {
        request->protocol_version = SH_HTTP_PROTOCOL_VERSION_1_0;
    }
    else
    {
        return SH_HTTP_PARSE_RESULT_INVALID;
    }

    usize content_length = 0;

    for (;;)
    {
        ShString header_field = sh_string_split_left(&at, ShStringLiteral("\r\n"));

        if ((header_field.data + header_field.count) == at.data)
        {
            return SH_HTTP_PARSE_RESULT_HEADER_INCOMPLETE;
        }

        if (header_field.count == 0)
        {
            break;
        }

        ShString field_name = sh_string_split_left_on_char(&header_field, ':');
        ShString field_value = header_field;

        if ((field_value.count > 0) && (field_value.data[0] == ' '))
        {
            field_value.count -= 1;
            field_value.data += 1;
        }

        ShHttpHeaderField *field = sh_array_append(request->header_fields);

        field->name = field_name;
        field->value = field_value;

        if (sh_string_equal_ascii_case_insensitive(field_name, ShStringLiteral("Content-Length")))
        {
            int64_t value;

            if (!sh_parse_integer(&field_value, &value) || (value < 0) || (field_value.count != 0))
            {
                return SH_HTTP_PARSE_RESULT_INVALID;
            }

            content_length = (usize) value;
        }
    }

    if (at.count < content_length)
    {
        return SH_HTTP_PARSE_RESULT_BODY_INCOMPLETE;
    }

    request->body.count = content_length;
    request->body.data = at.data;

    *request_size = (request->body.data + request->body.count) - request_string.data;

    return SH_HTTP_PARSE_RESULT_COMPLETE;
}

SH_HTTP_SERVER_DEF void
sh_http_server_destroy(ShHttpServer *http_server)
{
#  if SH_PLATFORM_UNIX
    close(http_server->socket);

    for (uint16_t i = 0; i < http_server->client_count; i += 1)
    {
        close(http_server->clients[i].socket);
    }

    http_server->client_count = 0;
#  else
    assert(!"unimplemented");
#  endif

    sh_free(http_server->allocator, http_server->allocation);
}

#  undef ARENA_CAPACITY
#  undef INPUT_BUFFER_SIZE

#endif // SH_HTTP_SERVER_IMPLEMENTATION

/*
MIT License

Copyright (c) 2025 Julius Range-Lüdemann

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
*/
