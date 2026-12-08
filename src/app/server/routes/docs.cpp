#include "route.h"

#ifdef APP_INCLUDE_DOCS
#include "docs_content.h"

#include <drogon/drogon.h>

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace APP_NAMESPACE::route_detail {

namespace {

using namespace drogon;

HttpResponsePtr render_chapter(const std::string& asset_prefix,
                               std::size_t number) {
    const auto& chapters = docs_content::chapters;
    const auto& chapter = chapters[number - 1];
    using Links = std::vector<std::pair<std::string, std::string_view>>;

    Links navigation;
    for (const auto& entry : chapters)
        navigation.emplace_back("/docs/" + std::string(entry.slug),
                                entry.title);

    Links outline;
    for (const auto& heading : chapter.outline)
        outline.emplace_back("#" + std::string(heading.id), heading.label);

    HttpViewData data;
    data.insert("public_url_prefix", HttpViewData::htmlTranslate(asset_prefix));
    data.insert("chapter_title", HttpViewData::htmlTranslate(chapter.title));
    data.insert("chapter_html", std::string(chapter.html));
    data.insert("chapter_number", number);
    data.insert("chapters", std::move(navigation));
    data.insert("outline", std::move(outline));
    return HttpResponse::newHttpViewResponse("AppViews::docs", data);
}

Task<HttpResponsePtr> docs_home(const std::string& asset_prefix,
                                HttpRequestPtr) {
    co_return render_chapter(asset_prefix, 1);
}

Task<HttpResponsePtr> docs_chapter(const std::string& asset_prefix,
                                   HttpRequestPtr, std::string slug) {
    const auto& chapters = docs_content::chapters;
    const auto chapter =
        std::ranges::find(chapters, slug, &docs_content::Chapter::slug);
    if (chapter == chapters.end())
        co_return HttpResponse::newNotFoundResponse();

    const auto number =
        static_cast<std::size_t>(chapter - chapters.begin()) + 1;
    co_return render_chapter(asset_prefix, number);
}

}

void register_docs_routes(ServerRuntime& runtime) {
    runtime.routes<"/docs">()
        .with(runtime.config().public_url_prefix)
        .get<"">(docs_home)
        .get<"/{1}">(docs_chapter)
        .build();
}

}
#endif
