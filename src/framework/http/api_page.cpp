#include "api_page.h"

namespace APP_NAMESPACE::detail {

std::string api_page(const std::string& path, const std::string& json,
                     bool live_test) {
    const auto spec = path + "/openapi.json";
    std::string embedded;
    embedded.reserve(json.size());
    for (char byte : json) {
        if (byte == '<')
            embedded += "\\u003c";
        else
            embedded += byte;
    }

    return R"html(<!doctype html>
<html lang="en">
<head>
    <meta charset="utf-8">
    <meta name="viewport" content="width=device-width, initial-scale=1">
    <meta http-equiv="Content-Security-Policy"
          content="default-src 'self'; script-src 'self' 'unsafe-inline'; style-src 'self' 'unsafe-inline'; img-src 'self' data:; font-src 'self' data:; connect-src 'self'">
    <title>API reference</title>
</head>
<body>
    <noscript><a download="openapi.json" href=")html" +
           spec + R"html(">Download OpenAPI</a></noscript>
    <!-- Scalar reserves api-reference for automatic initialization. -->
    <div id="drakoforge-reference"></div>
    <script id="openapi-document" type="application/json">)html" +
           embedded + R"html(</script>
    <script src=")html" +
           path + R"html(/scalar.js"></script>
    <script>
        Scalar.createApiReference('#drakoforge-reference', {
            content: JSON.parse(document.getElementById('openapi-document').textContent),
            servers: [{ url: window.location.origin, description: 'Current server' }],
            hideTestRequestButton: )html" +
           (live_test ? "false" : "true") + R"html(,
            authentication: { preferredSecurityScheme: 'bearer' },
            persistAuth: false,
            showDeveloperTools: 'never',
            withDefaultFonts: false,
            telemetry: false,
            hideClientButton: true,
            agent: { disabled: true },
            mcp: { disabled: true },
            documentDownloadType: 'json'
        });
    </script>
</body>
</html>
)html";
}

std::string scalar_bundle() {
    static constexpr char source[] =
#include "scalar_bundle.inc"
        ;
    return std::string(source, sizeof(source) - 1);
}

}
