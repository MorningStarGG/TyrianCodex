#include "app/wiki/WikiService.h"

#include "api/core/Connection.h"
#include "api/core/Http.h"
#include "util/Json.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <type_traits>
#include <unordered_set>

namespace fs = std::filesystem;

namespace Wiki
{
    namespace
    {
        constexpr const char *kArticlePrefixes[] = {"https://wiki.guildwars2.com/wiki/",
            "http://wiki.guildwars2.com/wiki/", "wiki.guildwars2.com/wiki/", "/wiki/"};
        constexpr const char *kWikiBase = "https://wiki.guildwars2.com";
        constexpr const char *kCssUrl =
            "https://wiki.guildwars2.com/load.php?lang=en&modules=site.styles&only=styles&skin=monobook";

        std::string Trim(std::string s)
        {
            while (!s.empty() && std::isspace((unsigned char)s.front()))
                s.erase(s.begin());
            while (!s.empty() && std::isspace((unsigned char)s.back()))
                s.pop_back();
            return s;
        }

        std::string Lower(std::string s)
        {
            for (char &c : s)
                c = (char)std::tolower((unsigned char)c);
            return s;
        }

        std::uint64_t Fnv1a(const std::string &s)
        {
            std::uint64_t h = 1469598103934665603ull;
            for (unsigned char c : s)
            {
                h ^= c;
                h *= 1099511628211ull;
            }
            return h;
        }

        std::string HexHash(const std::string &s)
        {
            char b[32];
            std::snprintf(b, sizeof(b), "%016llx", (unsigned long long)Fnv1a(s));
            return b;
        }

        std::string ReadFile(const std::string &path)
        {
            std::ifstream f(path, std::ios::binary);
            if (!f)
                return {};
            return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        }

        // Delegate to the shared util/Json atomic writer (single implementation -> no drift, .tmp-leak fix).
        void WriteAtomic(const std::string &path, const std::string &bytes) { Json::WriteAtomic(path, bytes); }

        std::vector<std::string> LoadStringList(const std::string &path)
        {
            std::vector<std::string> out;
            const std::string raw = ReadFile(path);
            if (raw.empty())
                return out;
            try
            {
                nlohmann::json j = nlohmann::json::parse(raw);
                if (!j.is_array())
                    return out;
                for (const auto &v : j)
                    if (v.is_string())
                        out.push_back(v.get<std::string>());
            }
            catch (...)
            {
            }
            return out;
        }

        void SaveStringList(const std::string &path, const std::vector<std::string> &values)
        {
            nlohmann::json j = nlohmann::json::array();
            for (const std::string &v : values)
                j.push_back(v);
            WriteAtomic(path, j.dump(2, ' ', false, nlohmann::json::error_handler_t::replace));
        }

        bool StartsWithI(const std::string &s, const char *prefix)
        {
            const std::string p(prefix);
            if (s.size() < p.size())
                return false;
            for (size_t i = 0; i < p.size(); ++i)
                if (std::tolower((unsigned char)s[i]) != std::tolower((unsigned char)p[i]))
                    return false;
            return true;
        }

        std::string DecodePath(const std::string &input)
        {
            auto hex = [](char c) -> int
            {
                if (c >= '0' && c <= '9')
                    return c - '0';
                if (c >= 'a' && c <= 'f')
                    return 10 + (c - 'a');
                if (c >= 'A' && c <= 'F')
                    return 10 + (c - 'A');
                return -1;
            };
            std::string decoded;
            decoded.reserve(input.size());
            for (size_t i = 0; i < input.size(); ++i)
            {
                if (input[i] == '%' && i + 2 < input.size())
                {
                    const int hi = hex(input[i + 1]);
                    const int lo = hex(input[i + 2]);
                    if (hi >= 0 && lo >= 0)
                    {
                        decoded.push_back((char)((hi << 4) | lo));
                        i += 2;
                        continue;
                    }
                }
                decoded.push_back(input[i]);
            }
            return decoded;
        }

        std::string ResponseError(const Api::Http::RawResponse &response)
        {
            if (response.networkError)
                return response.errorText.empty() ? "Wiki connection failed." : response.errorText;
            if (response.status != 200)
                return "Wiki request failed (HTTP " + std::to_string(response.status) + ").";
            const auto body = nlohmann::json::parse(response.body, nullptr, false);
            if (body.contains("error") && body["error"].is_object())
            {
                const auto &error = body["error"];
                for (const char *key : {"info", "code"})
                    if (error.contains(key) && error[key].is_string() && !error[key].get_ref<const std::string &>().empty())
                        return error[key].get<std::string>();
            }
            return "Could not read the wiki response.";
        }

        std::string StripTags(const std::string &s)
        {
            std::string out;
            bool tag = false;
            for (char c : s)
            {
                if (c == '<')
                {
                    tag = true;
                    continue;
                }
                if (c == '>')
                {
                    tag = false;
                    continue;
                }
                if (!tag)
                    out.push_back(c);
            }
            return out;
        }

        std::string PlainHtmlText(const std::string &html)
        {
            return Trim(DecodeHtmlEntities(StripTags(html)));
        }

        std::string JsonText(const nlohmann::json &j)
        {
            if (j.is_string())
                return j.get<std::string>();
            if (j.is_object())
            {
                auto it = j.find("*");
                if (it != j.end() && it->is_string())
                    return it->get<std::string>();
            }
            return {};
        }

        std::vector<Section> ParseSections(const nlohmann::json &parse)
        {
            std::vector<Section> out;
            auto it = parse.find("sections");
            if (it == parse.end() || !it->is_array())
                return out;
            for (const auto &s : *it)
            {
                Section sec;
                if (auto v = s.find("line"); v != s.end() && v->is_string())
                    sec.line = v->get<std::string>();
                if (auto v = s.find("anchor"); v != s.end() && v->is_string())
                    sec.anchor = v->get<std::string>();
                if (auto v = s.find("level"); v != s.end())
                {
                    if (v->is_number_integer())
                        sec.level = v->get<int>();
                    else if (v->is_string())
                        sec.level = std::atoi(v->get<std::string>().c_str());
                }
                if (!sec.line.empty() && !sec.anchor.empty())
                    out.push_back(std::move(sec));
            }
            return out;
        }

        std::vector<std::pair<std::string, std::string>> WikiHeaders()
        {
            return {
                {"User-Agent", "TyrianCodex/0.1 native wiki reader (https://github.com/MorningStarGG/TyrianCodex)"},
                {"Accept", "application/json, text/css;q=0.9, */*;q=0.8"},
                {"Accept-Language", "en-US,en;q=0.9"},
            };
        }

        std::string BuildApiUrl(const std::vector<std::pair<std::string, std::string>> &q)
        {
            std::string url = std::string(kWikiBase) + "/api.php?";
            for (size_t i = 0; i < q.size(); ++i)
            {
                if (i)
                    url += '&';
                url += Api::UrlEncode(q[i].first);
                url += '=';
                url += Api::UrlEncode(q[i].second);
            }
            return url;
        }

        bool ParsePageBody(const std::string &raw, const std::string &fallbackTitle, const std::string &css, bool fromCache, Page &out)
        {
            try
            {
                nlohmann::json j = nlohmann::json::parse(raw);
                const nlohmann::json *parse = nullptr;
                if (auto it = j.find("parse"); it != j.end() && it->is_object())
                    parse = &(*it);
                if (!parse)
                    return false;

                out = {};
                out.title = fallbackTitle;
                if (auto it = parse->find("title"); it != parse->end() && it->is_string())
                    out.title = it->get<std::string>();
                out.displayTitle = out.title;
                if (auto it = parse->find("displaytitle"); it != parse->end() && it->is_string())
                {
                    const std::string plain = PlainHtmlText(it->get<std::string>());
                    if (!plain.empty())
                        out.displayTitle = plain;
                }
                if (auto it = parse->find("revid"); it != parse->end() && it->is_number())
                    out.revid = it->get<long long>();
                if (auto it = parse->find("text"); it != parse->end())
                    out.html = JsonText(*it);
                out.css = css;
                out.sections = ParseSections(*parse);
                out.canonicalUrl = std::string(kWikiBase) + "/wiki/" + Api::UrlEncode(out.title);
                out.fromCache = fromCache;
                return !out.html.empty();
            }
            catch (...)
            {
                return false;
            }
        }
    }

    bool IsArticleUrl(const std::string &input)
    {
        for (const char *prefix : kArticlePrefixes)
            if (StartsWithI(input, prefix)) return true;
        return false;
    }

    Destination ParseDestination(std::string input)
    {
        input = Trim(std::move(input));
        Destination result;
        if (const auto hash = input.find('#'); hash != std::string::npos)
        {
            result.fragment = DecodePath(input.substr(hash + 1));
            input.erase(hash);
        }
        for (const char *prefix : kArticlePrefixes)
        {
            if (!StartsWithI(input, prefix)) continue;
            input.erase(0, std::char_traits<char>::length(prefix));
            if (const auto query = input.find('?'); query != std::string::npos) input.erase(query);
            input = DecodePath(input);
            break;
        }
        std::replace(input.begin(), input.end(), '_', ' ');
        result.title = Trim(std::move(input));
        return result;
    }

    bool IsAllowedImageHost(const std::string &absoluteUrl)
    {
        return StartsWithI(absoluteUrl, "https://wiki.guildwars2.com/") || StartsWithI(absoluteUrl, "https://wiki.guildwars.com/");
    }

    std::string DecodeHtmlEntities(const std::string &s)
    {
        std::string out;
        out.reserve(s.size());
        for (size_t i = 0; i < s.size(); ++i)
        {
            if (s.compare(i, 5, "&amp;") == 0)
            {
                out += '&';
                i += 4;
            }
            else if (s.compare(i, 4, "&lt;") == 0)
            {
                out += '<';
                i += 3;
            }
            else if (s.compare(i, 4, "&gt;") == 0)
            {
                out += '>';
                i += 3;
            }
            else if (s.compare(i, 6, "&quot;") == 0)
            {
                out += '"';
                i += 5;
            }
            else if (s.compare(i, 5, "&#39;") == 0)
            {
                out += '\'';
                i += 4;
            }
            else
                out.push_back(s[i]);
        }
        return out;
    }

    void Service::Init(const std::string &addonDir)
    {
        if (m_running.exchange(true))
            return;
        Api::Http::Resume(Api::Http::Scope::Wiki);
        m_cacheDir = addonDir + "\\cache\\wiki\\v1";
        m_dataDir = addonDir; // bookmarks/history/recent are user data -> the addon root, beside progress.json
        std::error_code ec;
        fs::create_directories(m_dataDir, ec);
        fs::create_directories(m_cacheDir + "\\pages", ec);
        fs::create_directories(m_cacheDir + "\\search", ec);
        fs::create_directories(m_cacheDir + "\\css", ec);
        LoadLists();
        m_worker = std::thread([this]
                               { WorkerLoop(); });
        m_ready = true;
    }

    void Service::Shutdown()
    {
        {
            // Serialize the predicate change with WorkerLoop entering wait.
            std::lock_guard<std::mutex> lock(m_mtx);
            if (!m_running.exchange(false))
                return;
        }
        m_cv.notify_all();
        Api::Http::Abort(Api::Http::Scope::Wiki);
        if (m_worker.joinable())
            m_worker.join();
        m_ready = false;
        for (auto &weak : m_pending)
            if (auto request = weak.lock(); request && request->Loading()) request->Cancel();
        m_pending.clear();
        m_jobs = {};
        m_completions = {};
        SaveLists();
    }

    void Service::Pump()
    {
        std::queue<std::function<void()>> ready;
        {
            std::lock_guard<std::mutex> lock(m_mtx);
            std::swap(ready, m_completions);
        }
        while (!ready.empty())
        {
            auto fn = std::move(ready.front());
            ready.pop();
            try
            {
                fn();
            }
            catch (...)
            {
            }
        }
        SaveLists();
    }

    void Service::Enqueue(std::function<void()> job)
    {
        {
            std::lock_guard<std::mutex> lock(m_mtx);
            m_jobs.push(std::move(job));
        }
        m_cv.notify_one();
    }

    void Service::Post(std::function<void()> done)
    {
        std::lock_guard<std::mutex> lock(m_mtx);
        m_completions.push(std::move(done));
    }

    void Service::WorkerLoop()
    {
        for (;;)
        {
            std::function<void()> job;
            {
                std::unique_lock<std::mutex> lock(m_mtx);
                m_cv.wait(lock, [this]
                          { return !m_running || !m_jobs.empty(); });
                if (!m_running)
                    return;
                job = std::move(m_jobs.front());
                m_jobs.pop();
            }
            try
            {
                job();
            }
            catch (...)
            {
            }
        }
    }

    template<class T, class Worker>
    std::shared_ptr<Request<T>> Service::Start(Worker worker)
    {
        auto request = std::make_shared<Request<T>>();
        request->id = m_nextId++;
        if (!m_running)
        {
            request->Cancel();
            return request;
        }
        m_pending.erase(std::remove_if(m_pending.begin(), m_pending.end(), [](const auto &weak) {
            const auto pending = weak.lock();
            return !pending || !pending->Loading();
        }), m_pending.end());
        m_pending.emplace_back(request);
        std::weak_ptr<Request<T>> owner = request;
        Enqueue([this, owner, worker = std::move(worker)] {
            if (owner.expired()) return;
            T value;
            std::string error;
            try { value = worker(); }
            catch (const std::exception &e) { error = *e.what() ? e.what() : "Wiki request failed."; }
            catch (...) { error = "Wiki request failed."; }
            Post([this, owner, value = std::move(value), error = std::move(error)]() mutable {
                const auto result = owner.lock();
                if (!result || !result->Loading()) return;
                result->error = std::move(error);
                result->value = std::move(value);
                result->status = result->error.empty() ? RequestStatus::Success : RequestStatus::Failure;
                if constexpr (std::is_same_v<T, Page>)
                    if (result->status == RequestStatus::Success) PushHistory(result->value.title);
            });
        });
        return request;
    }

    PageRequest Service::OpenPage(const std::string &title, bool forceRefresh)
    {
        return Start<Page>([this, title, forceRefresh] { return LoadPageWorker(title, forceRefresh); });
    }

    SearchRequest Service::Search(const std::string &query, bool refresh)
    {
        return Start<std::vector<SearchResult>>([this, query, refresh] { return SearchWorker(query, refresh); });
    }

    std::string Service::LoadCssWorker(bool forceRefresh)
    {
        const std::string path = m_cacheDir + "\\css\\site.styles.css";
        if (!forceRefresh)
        {
            std::string cached = ReadFile(path);
            if (!cached.empty())
                return cached;
        }
        Api::Http::RawResponse resp = Api::Http::Get(kCssUrl, WikiHeaders(), Api::Http::Scope::Wiki);
        if (resp.status == 200 && !resp.body.empty())
        {
            WriteAtomic(path, resp.body);
            return resp.body;
        }
        return ReadFile(path);
    }

    Page Service::LoadPageWorker(const std::string &title, bool forceRefresh)
    {
        if (title.empty()) throw std::runtime_error("Missing wiki title.");
        Page page;
        std::string css = LoadCssWorker(forceRefresh);
        const std::string pagePath = m_cacheDir + "\\pages\\" + HexHash(Lower(title)) + ".json";

        if (!forceRefresh)
        {
            const std::string cached = ReadFile(pagePath);
            if (!cached.empty() && ParsePageBody(cached, title, css, true, page))
                return page;
        }

        const std::string url = BuildApiUrl({
            {"action", "parse"},
            {"format", "json"},
            {"formatversion", "2"},
            {"redirects", "1"},
            {"page", title},
            {"prop", "text|sections|displaytitle|revid"}, // only these are parsed into Page (smaller response)
            {"disablelimitreport", "1"},
            {"disableeditsection", "1"},
        });
        Api::Http::RawResponse resp = Api::Http::Get(url, WikiHeaders(), Api::Http::Scope::Wiki);
        if (!resp.networkError && resp.status == 200 && ParsePageBody(resp.body, title, css, false, page))
        {
            WriteAtomic(pagePath, resp.body);
            return page;
        }
        // A failed forced refresh must leave the open page and scroll position intact.
        throw std::runtime_error(ResponseError(resp));
    }

    std::vector<SearchResult> Service::SearchWorker(const std::string &query, bool refresh)
    {
        std::vector<SearchResult> results;
        const std::string path = m_cacheDir + "\\search\\" + HexHash(Lower(query)) + ".json";
        std::string body = refresh ? std::string{} : ReadFile(path);
        auto j = nlohmann::json::parse(body, nullptr, false);
        const auto valid = [&] {
            const auto q = j.find("query");
            if (q == j.end() || !q->is_object()) return false;
            bool foundList = false;
            for (const char *key : {"prefixsearch", "search"})
            {
                const auto list = q->find(key);
                if (list == q->end()) continue;
                if (!list->is_array()) return false;
                foundList = true;
                for (const auto &hit : *list)
                    if (!hit.contains("title") || !hit["title"].is_string() ||
                        (hit.contains("snippet") && !hit["snippet"].is_string())) return false;
            }
            return foundList;
        };
        if (!valid())
        {
            const std::string url = BuildApiUrl({
                {"action", "query"},
                {"format", "json"},
                {"formatversion", "2"},
                {"list", "prefixsearch|search"},
                {"pssearch", query},
                {"pslimit", "8"},
                {"srsearch", query},
                {"srlimit", "8"},
            });
            Api::Http::RawResponse resp = Api::Http::Get(url, WikiHeaders(), Api::Http::Scope::Wiki);
            j = nlohmann::json::parse(resp.body, nullptr, false);
            if (resp.networkError || resp.status != 200 || !valid())
                throw std::runtime_error(ResponseError(resp));
            WriteAtomic(path, resp.body);
        }

        {
            std::unordered_set<std::string> seen;
            const auto add = [&](const std::string &title, const std::string &snippet)
            {
                if (title.empty())
                    return;
                const std::string key = Lower(title);
                if (!seen.insert(key).second)
                    return;
                results.push_back(SearchResult{title, StripTags(snippet)});
            };
            const nlohmann::json &q = j["query"];
            if (auto it = q.find("prefixsearch"); it != q.end() && it->is_array())
                for (const auto &r : *it)
                    add(r.value("title", ""), "");
            if (auto it = q.find("search"); it != q.end() && it->is_array())
                for (const auto &r : *it)
                    add(r.value("title", ""), r.value("snippet", ""));
        }
        return results;
    }

    void Service::LoadLists()
    {
        m_history = LoadStringList(m_dataDir + "\\wiki_history.json");
        m_bookmarks = LoadStringList(m_dataDir + "\\wiki_bookmarks.json");
    }

    void Service::SaveLists()
    {
        if (!m_listsDirty)
            return;
        try
        {
            SaveStringList(m_dataDir + "\\wiki_history.json", m_history);
            SaveStringList(m_dataDir + "\\wiki_bookmarks.json", m_bookmarks);
            m_listsDirty = false;
        }
        catch (const std::exception &)
        {
            // A path conversion or serialization error must not interrupt
            // worker teardown. Keep the changes pending for the next flush.
        }
    }

    void Service::SaveOpenTabs(const std::vector<std::string> &titles, int active)
    {
        nlohmann::json j;
        j["active"] = active;
        nlohmann::json arr = nlohmann::json::array();
        for (const std::string &s : titles)
            arr.push_back(s);
        j["tabs"] = arr;
        WriteAtomic(m_dataDir + "\\wiki_tabs.json", j.dump(2));
    }

    bool Service::LoadOpenTabs(std::vector<std::string> &titles, int &active)
    {
        titles.clear();
        active = 0;
        const std::string raw = ReadFile(m_dataDir + "\\wiki_tabs.json");
        if (raw.empty())
            return false;
        try
        {
            nlohmann::json j = nlohmann::json::parse(raw);
            if (j.is_object())
            {
                active = j.value("active", 0);
                if (auto it = j.find("tabs"); it != j.end() && it->is_array())
                    for (const auto &v : *it)
                        if (v.is_string())
                            titles.push_back(v.get<std::string>());
            }
        }
        catch (...)
        {
            return false;
        }
        return !titles.empty();
    }

    // The single "History" list: de-duplicated, most-recent-first. Re-opening a page moves its one entry to the
    // top rather than appending a repeat. (Replaced the old Recent/History split, which were near-duplicates.)
    void Service::PushHistory(const std::string &title)
    {
        if (title.empty())
            return;
        m_history.erase(std::remove(m_history.begin(), m_history.end(), title), m_history.end());
        m_history.insert(m_history.begin(), title);
        if (m_history.size() > 100)
            m_history.resize(100);
        m_listsDirty = true;
    }

    bool Service::IsBookmarked(const std::string &title) const
    {
        return std::find(m_bookmarks.begin(), m_bookmarks.end(), title) != m_bookmarks.end();
    }

    void Service::ToggleBookmark(const std::string &title)
    {
        if (title.empty())
            return;
        auto it = std::find(m_bookmarks.begin(), m_bookmarks.end(), title);
        if (it != m_bookmarks.end())
            m_bookmarks.erase(it);
        else
            m_bookmarks.insert(m_bookmarks.begin(), title);
        m_listsDirty = true; // flushed by Pump() or by Shutdown() if there is no next frame
    }
}
