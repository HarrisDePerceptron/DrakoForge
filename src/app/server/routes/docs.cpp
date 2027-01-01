#include "route.h"

#ifdef APP_INCLUDE_DOCS
#include "docs_content.h"

#include <drogon/drogon.h>

#include <algorithm>
#include <iterator>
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

    Links navigation;
    navigation.reserve(std::size(chapters));
    std::ranges::transform(
        chapters, std::back_inserter(navigation), [](const auto& entry) {
            return Links::value_type{"/docs/" + std::string(entry.slug),
                                     entry.title};
        });

    Links outline;
    outline.reserve(std::size(chapter.outline));
    std::ranges::transform(
        chapter.outline, std::back_inserter(outline), [](const auto& heading) {
            return Links::value_type{"#" + std::string(heading.id),
                                     heading.label};
        });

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
