#include "route.h"

#include "app/routes/dto/upload_dtos.h"
#include "framework/auth/auth.h"
#include "framework/http/json_response.h"
#include "framework/storage/uploads.h"

#include <drogon/drogon.h>

#include <expected>
#include <functional>
#include <string>
#include <utility>

namespace APP_NAMESPACE {

namespace {

using namespace drogon;

constexpr RoutePath download_prefix{"/public/uploads"};

Task<APP_NAMESPACE::Result<UploadResult, 201>>
upload(const ServerRuntime& runtime, UploadedFile input) {
    auto& request = input.request;
    auto save_file = [request,
                      &runtime] -> std::expected<std::string, UploadError> {
        MultiPartParser parser;
        if (parser.parse(request) != 0 || parser.getFiles().size() != 1 ||
            parser.getFiles().front().getItemName() != "file") {
            return std::unexpected(UploadError::empty);
        }
        return runtime.uploads().save(parser.getFiles().front().fileContent());
    };
    const auto saved = co_await runtime.run_blocking(std::move(save_file));

    if (!saved) {
        switch (saved.error()) {
        case UploadError::empty:
            co_return api_error(*request, k400BadRequest, "VALIDATION_FAILED",
                                "Choose one file to upload.");
        case UploadError::too_large: {
            const auto limit = runtime.uploads().maximum_bytes();
            auto message = limit == max_upload_bytes
                               ? std::string("The file exceeds 10 MiB.")
                               : "The file exceeds the " +
                                     std::to_string(limit) + " byte limit.";
            co_return api_error(*request, k413RequestEntityTooLarge,
                                "PAYLOAD_TOO_LARGE", std::move(message));
        }
        case UploadError::unsupported:
            co_return api_error(*request, k415UnsupportedMediaType,
                                "UNSUPPORTED_MEDIA_TYPE",
                                "Choose a PDF or a supported image.");
        }
    }

    const auto url = std::string(download_prefix.view()) + '/' + *saved;
    auto response = api_ok(*request, UploadResult{url}, k201Created);
    response->addHeader("Location", url);
    co_return response;
}

Task<FileResult> download(const ServerRuntime& runtime, HttpRequestPtr request,
                          std::string name) {
    auto read_file = [&runtime, request = std::move(request),
                      name = std::move(name)] {
        const auto file = runtime.uploads().find(name);
        if (!file)
            return api_error(*request, k404NotFound, "NOT_FOUND",
                             "Upload not found.");
        auto response = HttpResponse::newFileResponse(
            file->first.string(), name, CT_CUSTOM,
            std::string(file->second.mime), request);
        response->addHeader("X-Content-Type-Options", "nosniff");
        return response;
    };
    co_return co_await runtime.run_blocking(std::move(read_file));
}

}

void register_upload_routes(ServerRuntime& runtime) {
    runtime.routes<"/api">()
        .with(std::cref(runtime))
        .post<"/uploads">(Auth(), upload)
        .document(ApiDoc("Upload file")
                      .error(413, "File too large")
                      .error(415, "Unsupported file type"))
        .build();

    runtime.routes<download_prefix>()
        .with(std::cref(runtime))
        .get<"/{1}">(download)
        .document(ApiDoc("Download file").error(404, "File not found"))
        .build();
}

}
