# Routing

Register routes during startup with `ServerRuntime::routes()`. The registrar tracks route groups and checks for duplicate method and path combinations.

## Register a handler

```cpp
Task<HttpResponsePtr> status(HttpRequestPtr request) {
    co_return api_ok(*request, std::map<std::string, bool>{{"ok", true}});
}

runtime.routes().get<"/status">(status).build();
```

Put middleware before the handler. Put bound dependencies before the request and then any path arguments in the named handler’s signature.

## Use prefixes and dependencies

```cpp
runtime.routes<"/api">()
    .with(services)
    .get<"/posts/{1}">(Auth(), view_post)
    .build();
```

The handler receives the bound service handle, then the request, then the value matched by `{1}`.

## Combine route groups

`get()`, `post()`, and the other verb methods return a registrar that includes the new route. Chain them to use the same prefix. Use `.merge()` to combine independent groups mounted on the same runtime, then call `.build()`.

The compiler checks for clashes within a group or a merge. Startup checks for clashes across groups built separately. See [CRUD](/docs/crud) for combining generated and custom endpoints.

## Path matching

Use an empty suffix to match the prefix itself, or `"/"` to match the
trailing-slash form. Compile-time route paths accept letters, digits, hyphens,
underscores, and tildes in literal segments. Use numbered placeholders such as
`{1}` for whole path segments.

Clash checks compare literal segments case-insensitively and apply per HTTP
method. Drogon gives literal routes precedence over parameterized routes, so a
literal match can return `405` even when an overlapping parameterized route
handles that method.

## Borrow dependencies

Registered handlers retain copies of bound values and shared service handles.
Use `std::ref` or `std::cref` to borrow objects that live through request
handling. For example, bind the runtime with `routes.with(std::cref(runtime))`
when a handler needs to [run blocking work](/docs/services#section-run-blocking-work).

## Automatic HTTP API reference

Call `runtime.api_docs()` after building the routes you want to publish. The
server snapshots the registered operations at startup. The demo uses the
following selection in `register_app_routes()`.

```cpp
runtime.api_docs(ApiDocs()
                     .include_prefix("/api")
                     .include_prefix("/status")
                     .include_prefix("/public/uploads"));
```

[API documentation settings](/docs/configuration#section-api-documentation)
control whether the server publishes the reference and shows **Test Request**.
Both default to on in debug builds and off in release builds.

When enabled, the public reference lives at `/apidocs`. The locally served Scalar bundle
renders the OpenAPI 3.1 document embedded in the page. The same document is
available at `/apidocs/openapi.json`. Set `xmake f --apidocs=n` to disable API documentation in the
demo. The framework guide has its own `--docs` option. Use `.title(...)`,
`.version(...)`, and `.path(...)` to customize the reference. With no prefix
filter, all previously built routes are included. Use `.exclude("/api/private")`
for an exact registered path.

### Try requests from the reference

Scalar targets the origin serving `/apidocs` and labels it **Current server**.
Use **Test Request** on `POST /api/login` with your username and password.
Copy `data[0].access_token` from the response into Scalar’s bearer token
field, then try `GET /api/me`. Scalar keeps the entered token in memory
for the current page session. Requests run against the selected server,
and write operations can change its data.

### Typed handlers

```cpp
struct Message {
    std::string text;
};

drogon::Task<Result<Message, 201>> echo(Body<Message> body) {
    co_return std::move(body.value);
}

void register_messages(ServerRuntime& runtime) {
    runtime.routes<"/api">().post<"/messages">(Auth(), echo).build();
}
```

The binder reads JSON into the body type and serializes the returned value
through `api_ok`. The reference derives the JSON fields, authentication,
status and response envelope from this declaration. Change the body limit
in bytes with `Body<Message, 4096>`. The default is 8192.

Place bound dependencies first, then any request pointer and typed inputs,
then positional path arguments. Use `Query<T>` for a struct of query fields,
`std::optional` for optional fields, and `Path<T>` for a parsed path value.
The router constructs `Path<T>` explicitly from each matching URL segment. Use direct initialization such as `Path<int>{"42"}` when constructing one yourself.
Read each wrapper through `.value`. A handler can return a prepared Drogon
response for errors, cookies or custom headers. Use `Result<void>` for an
empty data array and `Result<PagedResult<T>>` for numbered lists.
`UploadedFile` supplies the multipart request through `.request` for the
handler to parse. `FileResult` wraps a download response.

Raw Drogon handlers also get entries, with only the information available
at registration. Add optional details immediately after a route verb with
`.document(ApiDoc("Create message").tag("Messages").error(409, "Duplicate"))`.
Use this for business rules and errors that only occur inside a handler.
