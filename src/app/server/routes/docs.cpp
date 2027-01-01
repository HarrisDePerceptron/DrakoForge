#include "route.h"

#ifdef APP_INCLUDE_DOCS
#include "docs_content.h"

#include <drogon/drogon.h>

#include <algorithm>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace APP_NAMESPACE {

namespace {

using namespace drogon;

HttpResponsePtr render_chapter(const std::string& asset_prefix,
                               std::size_t number) {
    const auto& chapters = docs_content::chapters;
    const auto& chapter = chapters[number - 1];
    using Links = std::vector<std::pair<std::string, std::string_view>>;

    auto navigation = chapters | std::views::transform([](const auto& entry) {
                          return Links::value_type{
                              "/docs/" + std::string(entry.slug), entry.title};
                      }) |
                      std::ranges::to<Links>();

    auto outline = chapter.outline |
                   std::views::transform([](const auto& heading) {
                       return Links::value_type{"#" + std::string(heading.id),
                                                heading.label};
                   }) |
                   std::ranges::to<Links>();

    HttpViewData data;
    data.insert("public_url_prefix", HttpViewData::htmlTranslate(asset_prefix));
    data.insert("chapter_title", HttpViewData::htmlTranslate(chapter.title));
    data.insert("chapter_html", std::string(chapter.html));
    data.insert("chapter_number", number);
    data.insert("chapters", std::move(navigation));
    data.insert("outline", std::move(outline));
    return HttpResponse::newHttpViewResponse("AppViews::docs", data);
}

Task<HttpResponsePtr> docs_home(std::string asset_prefix, HttpRequestPtr) {
    co_return render_chapter(asset_prefix, 1);
}

Task<HttpResponsePtr> docs_chapter(std::string asset_prefix, HttpRequestPtr,
                                   std::string slug) {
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
