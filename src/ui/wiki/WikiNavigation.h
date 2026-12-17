#pragma once

#include "app/wiki/WikiService.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <utility>

namespace Wiki
{
    enum class Navigation { Open, Back, Forward, Refresh, Restore };

    // Owned by the tab, independent of its position in the strip. Commit history
    // only after a successful load so a failed Back/Forward is always retryable.
    struct NavigationState
    {
        PageRequest request;
        Destination target, current;
        Navigation action = Navigation::Open;
        std::vector<Destination> back, forward;
        std::string error;
        char query[512]{};
        SearchRequest search;
        std::string searchTerm;
        bool searchOpen = false, submit = false;
        double editedAt = 0;

        void SetQuery(const std::string &title)
        {
            std::snprintf(query, sizeof(query), "%s", title.c_str());
        }

        template<class T> static void Discard(std::shared_ptr<Request<T>> &pending)
        {
            if (pending && pending->Loading()) pending->Cancel();
            pending.reset();
        }

        void CloseSearch()
        {
            searchOpen = submit = false;
            Discard(search);
            searchTerm.clear();
        }

        void Jump(const std::string &fragment)
        {
            CloseSearch();
            Discard(request);
            error.clear();
            target = {};
            current.fragment = fragment;
            SetQuery(current.title);
        }

        const Destination &SavedDestination() const
        {
            return current.title.empty() ? target : current;
        }

        void Start(Service &service, Destination dest, Navigation kind)
        {
            if (dest.title.empty()) return;
            CloseSearch();
            Discard(request);
            target = std::move(dest);
            action = kind;
            error.clear();
            SetQuery(target.title);
            request = service.OpenPage(target.title, action == Navigation::Refresh);
        }

        // Keep the old document and both history stacks until its replacement is ready.
        template<class Prepare>
        bool Deliver(Prepare prepare)
        {
            if (!request || request->Loading()) return false;
            if (request->status != RequestStatus::Success)
            {
                Fail(request->error);
                return false;
            }
            const std::string canonical = request->value.title;
            try { prepare(std::move(request->value)); }
            catch (...)
            {
                Fail("Could not prepare this article.");
                return false;
            }
            Commit(canonical);
            return true;
        }

    private:
        void Commit(const std::string &canonical)
        {
            if (action == Navigation::Back && !back.empty()) back.pop_back();
            if (action == Navigation::Forward && !forward.empty()) forward.pop_back();
            if (action == Navigation::Open) forward.clear();
            if (!current.title.empty() && action != Navigation::Restore && action != Navigation::Refresh)
            {
                auto &history = action == Navigation::Back ? forward : back;
                history.push_back(current);
                if (history.size() > 80) history.erase(history.begin());
            }
            current = {canonical, target.fragment};
            target = {};
            request.reset();
            if (!searchOpen) SetQuery(current.title);
        }

        void Fail(std::string reason)
        {
            request.reset();
            error = reason.empty() ? "Could not load wiki article." : std::move(reason);
        }

    public:
        static std::string SearchKey(std::string s)
        {
            for (char &c : s)
                c = c == '_' ? ' ' : char(std::tolower((unsigned char)c));
            return s;
        }

        void Search(Service &service, const std::string &text, bool go, bool retry = false)
        {
            searchOpen = true;
            submit = go;
            if (text.size() < 2) { CloseSearch(); return; }
            if (!retry && search && searchTerm == text &&
                (search->Loading() || search->status == RequestStatus::Success)) return;
            Discard(search);
            searchTerm = text;
            search = service.Search(text, retry);
        }

        // A submitted search may finish while a different tab is active.
        void ResolveSearch(Service &service)
        {
            if (!submit || !search || search->status != RequestStatus::Success) return;
            submit = false;
            const auto key = SearchKey(searchTerm);
            const auto results = search;
            for (const auto &hit : results->value)
            {
                if (SearchKey(hit.title) != key) continue;
                Start(service, {hit.title, {}}, Navigation::Open);
                return;
            }
        }
    };
}
