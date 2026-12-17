#pragma once

#include <atomic>
#include <condition_variable>
#include <functional>
#include <cstdint>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>

namespace Wiki
{
    struct Section
    {
        std::string line;
        std::string anchor;
        int         level = 1;
    };

    struct Page
    {
        std::string title;
        std::string displayTitle;
        std::string canonicalUrl;
        std::string html;
        std::string css;
        std::vector<Section> sections;
        long long revid = 0;
        bool fromCache = false;
    };

    struct SearchResult
    {
        std::string title;
        std::string snippet;
    };

    // The SINGLE auditable network allowlist for the wiki reader. Returns true only for the official
    // Guild Wars 2 / Guild Wars wiki image hosts. Used by the service (its own fetches build from
    // kWikiBase), by the litehtml container before any image fetch, and by the sanitizer to drop a
    // foreign-host <img src> before it ever reaches litehtml. `absoluteUrl` must be an absolute URL.
    bool IsAllowedImageHost(const std::string& absoluteUrl);

    // Minimal shared HTML entity decoder (&amp; &lt; &gt; &quot; &#39;). One definition used by both
    // the service and the sanitizer (was duplicated in each).
    std::string DecodeHtmlEntities(const std::string& s);

    struct Destination
    {
        std::string title;
        std::string fragment;
    };
    bool IsArticleUrl(const std::string &input);
    Destination ParseDestination(std::string input);

    enum class RequestStatus { Loading, Success, Failure, Cancelled };
    // Only the render thread touches results. Moving a tab preserves its requests.
    // Dropping the last owner cancels delivery, including an already queued completion.
    struct RequestState
    {
        uint64_t id = 0;
        RequestStatus status = RequestStatus::Loading;
        std::string error;
        void Cancel() { status = RequestStatus::Cancelled; }
        bool Loading() const { return status == RequestStatus::Loading; }
    };
    template<class T> struct Request : RequestState { T value; };
    using PageRequest = std::shared_ptr<Request<Page>>;
    using SearchRequest = std::shared_ptr<Request<std::vector<SearchResult>>>;

    class Service
    {
    public:
        void Init(const std::string& addonDir);
        void Shutdown();
        void Pump();

        // Accept a parsed title. URL decoding belongs exclusively to ParseDestination.
        PageRequest OpenPage(const std::string &title, bool forceRefresh = false);
        SearchRequest Search(const std::string &query, bool refresh = false);
        bool IsReady() const { return m_ready; }

        const std::vector<std::string>& History() const { return m_history; }
        const std::vector<std::string>& Bookmarks() const { return m_bookmarks; }
        bool IsBookmarked(const std::string& title) const;
        void ToggleBookmark(const std::string& title);

        // Browser-style open ARTICLE tabs (titles + active index): reader-owned state, but persisted to the addon
        // root (beside bookmarks/history) so a reload restores what was open. The service only provides the file I/O.
        void SaveOpenTabs(const std::vector<std::string>& titles, int active);
        bool LoadOpenTabs(std::vector<std::string>& titles, int& active);

    private:
        template<class T, class Worker>
        std::shared_ptr<Request<T>> Start(Worker worker);

        void Enqueue(std::function<void()> job);
        void Post(std::function<void()> done);
        void WorkerLoop();

        Page LoadPageWorker(const std::string &title, bool forceRefresh);
        std::vector<SearchResult> SearchWorker(const std::string &query, bool refresh);
        std::string LoadCssWorker(bool forceRefresh);

        void LoadLists();
        void SaveLists();
        void PushHistory(const std::string& title);

        std::string m_cacheDir;   // pages/search/css caches (safe to clear)
        std::string m_dataDir;    // addon root -- persistent user data (bookmarks/history/recent), NOT cache
        uint64_t m_nextId = 1;
        std::vector<std::weak_ptr<RequestState>> m_pending; // render thread only
        bool m_listsDirty = false;          // recent/history/bookmarks changed; flushed once in Pump()

        std::thread m_worker;
        mutable std::mutex m_mtx;
        std::condition_variable m_cv;
        std::queue<std::function<void()>> m_jobs;
        std::queue<std::function<void()>> m_completions;
        std::atomic<bool> m_running{ false };

        bool m_ready = false;
        std::vector<std::string> m_history;
        std::vector<std::string> m_bookmarks;
    };
}
