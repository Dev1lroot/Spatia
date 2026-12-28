// The loading screen (App::loading): what is being waited for, step by step, and how far along it is where that can
// be told. An instance of our own is started on a thread (its host reads the world), a world that came down is read
// on a thread, and only what must be done here (the GPU's part) is; the screen is drawn between.
#include "client/app.hpp"

#include <chrono>
#include <cstdlib>
#include <iostream>

namespace spatia {

namespace {
std::string mb(uint64_t bytes) {
    char b[32];
    std::snprintf(b, sizeof b, "%.1f MB", double(bytes) / (1024.0 * 1024.0));
    return b;
}
} // namespace

void App::cancelLoading() {
    pendingJoin_.reset();
    if (hostStarting_.valid()) {   // (it can't be stopped halfway: waited for, then stopped)
        hostStarting_.wait();
        hostStarting_.get();
        if (startingHost_) startingHost_->stop();
    }
    startingHost_.reset();
    if (levelReading_.valid()) levelReading_.wait(), levelReading_ = {};
    levelRead_.reset();
    worldReadyAt_ = -1, goInNow_ = false;
    loading = {};
}

void App::updateLoading() {
    Loading L;
    const std::string ours = startingHome_ || home_ ? "Going home" : startingSingle_ ? "Starting singleplayer" : "Creating the instance";
    // our own instance's host, starting
    if (hostStarting_.valid()) {
        if (hostStarting_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            L.on = true, L.title = ours;
            L.step = startingLevel_.empty() ? "Starting the host" : "The host is reading the world (" + startingLevel_ + ")";
            if (std::getenv("SPATIA_LOADING_LOG") && L.step != loading.step) std::cout << "[loading] " << now << " " << L.step << "\n";
            loading = L;
            return;
        }
        const std::string err = hostStarting_.get();
        if (!err.empty()) {
            status = "can't host: " + err;
            startingHost_.reset();
            loading = {};
            const bool wasHome = startingHome_;
            startingHome_ = false;
            if (wasHome) toStart();
            else goHome();
            return;
        }
        host = std::move(startingHost_);
        home_ = startingHome_, startingHome_ = false, homeDir_ = home_ ? startingKeep_ : "", homeScreensRead_ = false;
        host->log = [this](const std::string& s) {
            std::cout << "[host] " << s << "\n";
            chatLog.push_back("* " + s);
        };
        pendingJoin_ = PendingJoin{"127.0.0.1", startingCfg_.password, host->port(), 0};
    }
    // about to reach a host (the screen drawn first: reaching it holds this thread a moment)
    if (pendingJoin_) {
        if (pendingJoin_->frames++ >= 2) {
            const PendingJoin pj = *pendingJoin_;
            pendingJoin_.reset();
            worldReadyAt_ = -1, goInNow_ = false;
            if (!connectNow(pj.addr, pj.port, pj.password)) return;
            noteJoin_.reset();
            if (!host) noteJoin_ = pj;
            if (host && !startingSingle_ && host->port() != startingCfg_.port)
                chatLog.push_back("* port " + std::to_string(startingCfg_.port) + " is taken on this computer: yours is on port " + std::to_string(host->port()));
        } else {
            L.on = true, L.title = host ? ours : "Joining";
            L.step = host ? "Joining it" : "Reaching " + pendingJoin_->addr + ":" + std::to_string(pendingJoin_->port);
            if (std::getenv("SPATIA_LOADING_LOG") && L.step != loading.step) std::cout << "[loading] " << now << " " << L.step << "\n";
            loading = L;
            return;
        }
    }
    if (screen != Page::World || session.state() == Session::State::Idle || session.state() == Session::State::Closed) {
        loading = {};
        return;
    }
    L.title = host ? ours : "Joining " + (session.serverName.empty() ? std::string("the instance") : session.serverName);
    const std::string want = session.levelHash;
    if (session.state() == Session::State::Connecting) {
        L.on = true, L.step = "Signing in with your character";
    } else if (!want.empty() && want != worldHash_) {   // the world: down, read, built
        L.on = true;
        if (levelRead_) {
            L.step = "Building the world", L.progress = 1;
        } else if (levelReading_.valid()) {
            L.step = "Reading the world (" + mb(session.levelSize) + ")";
        } else {
            const float p = session.progress(want);
            L.progress = p;
            L.step = "Downloading the world: " + mb(uint64_t(double(session.levelSize) * double(p))) + " of " + mb(session.levelSize);
        }
    } else if (worldReadyAt_ >= 0 && !goInNow_ && now - worldReadyAt_ < 20) {   // those here: their avatars (a while at most)
        int n = 0, had = 0;
        float sum = 0;
        for (const auto& [id, p] : session.peers) {
            if (id == session.myId || p.avatarHash.empty()) continue;
            const float f = session.avatarProgress(p);
            ++n, had += f >= 1, sum += f;
        }
        if (had < n) {
            L.on = true, L.canSkip = true, L.progress = sum / float(n);
            L.step = "Downloading the avatars of those here: " + std::to_string(had) + " of " + std::to_string(n);
        }
    }
    if (std::getenv("SPATIA_LOADING_LOG") && (L.step != loading.step || L.on != loading.on))
        std::cout << "[loading] " << now << " " << (L.on ? L.title + ": " + L.step : std::string("done")) << "\n";
    if (!L.on && loading.on) worldReadyAt_ = worldReadyAt_ >= 0 ? -2 : worldReadyAt_;   // (done: the avatars no longer waited for)
    loading = L;
}

} // namespace spatia
