#include "api/core/Http.h"
#include "ui/gw2ui/TabLayout.h"
#include "ui/wiki/WikiNavigation.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <stdexcept>
#include <thread>

namespace
{
    using namespace Wiki;
    namespace fs = std::filesystem;
    std::atomic<bool> offline{false};

    void Check(bool condition, const char *message)
    {
        if (!condition) throw std::runtime_error(message);
    }

    struct Fixture
    {
        fs::path path = fs::temp_directory_path() /
            ("tc-wiki-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        Service service;
        Fixture()
        {
            Check(fs::create_directory(path), "temporary wiki directory");
            service.Init(path.string());
        }
        ~Fixture()
        {
            service.Shutdown();
            std::error_code ec;
            fs::remove_all(path, ec);
        }

        void Wait(const RequestState &request)
        {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (request.Loading())
            {
                Check(std::chrono::steady_clock::now() < deadline, "request stuck loading");
                service.Pump();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }

        bool Deliver(NavigationState &tab)
        {
            Check(bool(tab.request), "missing request");
            Wait(*tab.request);
            return tab.Deliver([](Page &&page) { Check(!page.html.empty(), "empty page delivered"); });
        }
    };

    void Destinations()
    {
        auto dest = ParseDestination("https://wiki.guildwars2.com/wiki/A%2BB_+_%2525?x=1#Test%20one");
        Check(dest.title == "A+B + %25" && dest.fragment == "Test one", "URL decoded incorrectly");
        dest = ParseDestination("/wiki/BUY-4373#vendor11");
        Check(dest.title == "BUY-4373" && dest.fragment == "vendor11", "vendor anchor");
        Check(ParseDestination("100%25").title == "100%25", "plain title decoded twice");
        Check(ParseDestination("#Recipes").title.empty(), "local anchor");
        Check(!IsArticleUrl("https://wiki.guildwars2.com.example/wiki/A"), "foreign host treated as internal");

        const std::vector<float> widths{210, 90, 130, 170, 135};
        for (float available : {150.f, 285.f, 480.f, 900.f})
            for (int active = 0; active < int(widths.size()); ++active)
            {
                auto r = Gw2Ui::VisibleTabs(widths, active, available, 6, 28);
                Check(r.first <= active && active < r.end, "selected tab hidden");
                float used = r.overflow ? 68.f : 0.f;
                for (int i = r.first; i < r.end; ++i)
                    used += std::min(r.maxWidth, widths[i]) + (i > r.first ? 6.f : 0.f);
                Check(used <= available && r.overflow == (available < 759.f), "tab strip overrun");
            }
    }

    void NavigationCases(Fixture &f)
    {
        auto &service = f.service;
        NavigationState first, other;
        first.Start(service, {"Stale", {}}, Navigation::Open);
        const auto old = first.request;
        other.Start(service, {"Second", {}}, Navigation::Open);
        first.Start(service, {"First", "Recipes"}, Navigation::Open);
        Check(old->status == RequestStatus::Cancelled && other.request->id != first.request->id, "superseded request");
        Check(f.Deliver(first) && f.Deliver(other), "concurrent loads");
        Check(first.current.title == "First" && first.current.fragment == "Recipes" && other.current.title == "Second",
              "background tab stole destination");
        Check(service.History().size() == 2, "cancelled load added to history");
        {
            NavigationState closed;
            closed.Start(service, {"Closed", {}}, Navigation::Open);
        }
        first.Start(service, {"Interrupted", {}}, Navigation::Open);
        Check(first.SavedDestination().title == "First", "uncommitted page displaced current session");
        first.Jump("Materials");
        Check(!first.request && first.SavedDestination().fragment == "Materials", "section did not cancel pending page");
        first.Jump("Recipes");
        first.Start(service, {"Second", {}}, Navigation::Open);
        Check(f.Deliver(first) && first.back.size() == 1 && service.History().size() == 2, "tab closed mid-request");
        first.Start(service, first.back.back(), Navigation::Back);
        Check(f.Deliver(first) && first.current.fragment == "Recipes" && first.forward.size() == 1, "back lost anchor");

        offline = true;
        first.Start(service, first.current, Navigation::Refresh);
        Check(!f.Deliver(first) && first.error == "Offline" && first.current.title == "First" && first.forward.size() == 1,
              "refresh failure replaced page");
        const auto cached = service.OpenPage("First");
        f.Wait(*cached);
        Check(cached->value.fromCache, "failed refresh discarded valid cache");
        offline = false;
        first.Start(service, first.target, first.action);
        Check(f.Deliver(first) && first.error.empty() && first.forward.size() == 1, "refresh retry lost history");
        first.Start(service, first.forward.back(), Navigation::Forward);
        f.Wait(*first.request);
        Check(!first.Deliver([](Page &&) { throw std::runtime_error("bad document"); }) &&
              first.current.title == "First" && first.forward.size() == 1, "failed preparation advanced history");
        first.Start(service, first.target, first.action);
        Check(f.Deliver(first) && first.current.title == "Second" && first.forward.empty(), "forward retry");

        for (auto title : {"Missing", "Throw", "Invalid", "Unavailable"})
        {
            first.Start(service, {title, {}}, Navigation::Open);
            Check(!f.Deliver(first) && !first.error.empty() && first.current.title == "Second" &&
                  first.back.size() == 1, "failed page replaced document or left a spinner");
            if (std::string(title) == "Missing") Check(first.error == "No such page.", "API error lost");
        }
        service.SaveOpenTabs({"First#Recipes", "Second", ""}, 1);
        std::vector<std::string> tabs;
        int active = -1;
        Check(service.LoadOpenTabs(tabs, active) && active == 1 && tabs.size() == 3 && ParseDestination(tabs[0]).fragment == "Recipes" && tabs[1] == "Second", "restore tabs");
    }

    void Searches(Fixture &f)
    {
        NavigationState a, b;
        auto &service = f.service;
        a.Search(service, "Stale", true);
        const auto prev = a.search;
        a.Search(service, "First", true);
        b.Search(service, "Second", false);
        f.Wait(*b.search);
        a.ResolveSearch(service);
        b.ResolveSearch(service);
        Check(prev->status == RequestStatus::Cancelled && !b.request && b.search->value.at(0).title == "Second" &&
              f.Deliver(a) && a.current.title == "First", "search submit crossed tabs");
        b.Search(service, "Broken", true);
        f.Wait(*b.search);
        b.ResolveSearch(service);
        Check(b.search->status == RequestStatus::Failure && !b.request, "bad search reported no matches");
        b.Search(service, "Empty", true);
        f.Wait(*b.search);
        b.ResolveSearch(service);
        Check(b.search->status == RequestStatus::Success && b.search->value.empty() && !b.request, "empty search");
        offline = true;
        b.Search(service, "Retry", true);
        f.Wait(*b.search);
        Check(b.search->status == RequestStatus::Failure, "search transport error");
        offline = false;
        b.ResolveSearch(service);
        b.Search(service, "Retry", b.submit, true);
        f.Wait(*b.search);
        b.ResolveSearch(service);
        Check(f.Deliver(b) && b.current.title == "Retry", "search retry");
        const auto pending = service.OpenPage("Quitting");
        service.Shutdown();
        Check(pending->status == RequestStatus::Cancelled && !service.OpenPage("Stopped")->Loading(), "unload left request pending");
    }
}

// Real worker, queue, parser and disk cache with deterministic HTTP responses.
namespace Api
{
    std::string UrlEncode(const std::string &s) { return s; } // test request titles are alphanumeric
}
namespace Api::Http
{
    void Resume(Scope) {}
    void Abort(Scope) {}
    RawResponse Get(const std::string &url, const std::vector<std::pair<std::string, std::string>> &, Scope)
    {
        if (offline) return {0, {}, {}, true, "Offline"};
        if (url.find("load.php") != std::string::npos) return {200, "body{margin:0}"};
        const bool search = url.find("&pssearch=") != std::string::npos;
        const std::string key = search ? "&pssearch=" : "&page=";
        const auto start = url.find(key) + key.size();
        const auto title = url.substr(start, url.find('&', start) - start);
        if (title == "Throw") throw std::runtime_error("worker failure");
        if (title == "Missing") return {200, R"({"error":{"code":"missingtitle","info":"No such page."}})"};
        if (title == "Unavailable") return {503};
        if (title == "Invalid") return {200, "<html>"};
        if (title == "Broken") return {200, R"({"query":{"search":{}}})"};
        if (title == "Empty") return {200, R"({"query":{"search":[]}})"};
        if (search) return {200, R"({"query":{"search":[{"title":")" + title + R"("}]}})"};
        return {200, R"({"parse":{"title":")" + title + R"(","text":"<p>ok</p>"}})"};
    }
}

int main()
{
    try
    {
        Destinations();
        Fixture f;
        NavigationCases(f);
        Searches(f);
        return 0;
    }
    catch (const std::exception &e)
    {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
