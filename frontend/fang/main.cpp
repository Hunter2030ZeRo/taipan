#include "index.hpp"
#include <charconv>
#include <cctype>
#include <condition_variable>
#include <deque>
#include <iostream>
#include <mutex>
#include <thread>

namespace fang {
namespace {
using namespace std::chrono_literals;

std::optional<std::string> read_message() {
    std::string line;
    size_t size = 0, header = 0;
    bool found = false;
    while (std::getline(std::cin, line)) {
        if (line.ends_with('\r')) line.pop_back();
        if (line.empty()) break;
        header += line.size();
        if (header > 8192) throw std::runtime_error("header too large");
        const auto sep = line.find(':');
        if (sep == std::string::npos) throw std::runtime_error("bad header");
        auto key = line.substr(0, sep);
        for (auto& c : key)
            c = std::tolower(static_cast<unsigned char>(c));
        if (key != "content-length") continue;
        auto start = line.find_first_not_of(" \t", sep + 1);
        if (found || start == std::string::npos) throw std::runtime_error("bad content length");
        const auto end = line.data() + line.size();
        const auto n = std::from_chars(line.data() + start, end, size);
        if (n.ec != std::errc{} || n.ptr != end || size > 32 * 1024 * 1024)
            throw std::runtime_error("invalid or excessive content length");
        found = true;
    }
    if (!std::cin) return {};
    if (!found) throw std::runtime_error("missing content length");
    std::string body(size, '\0');
    if (!std::cin.read(body.data(), size)) throw std::runtime_error("truncated body");
    return body;
}

void send(const Json& message) {
    const auto body = message.dump();
    std::cout << "Content-Length: " << body.size() << "\r\n\r\n" << body << std::flush;
}

void reject(const Json& id, int code, const std::string& message) {
    send(obj({{"jsonrpc", "2.0"}, {"id", id}, {"error", obj({{"code", code}, {"message", message}})}}));
}

void publish(const Document& doc) {
    send(obj({{"jsonrpc", "2.0"},
              {"method", "textDocument/publishDiagnostics"},
              {"params", obj({{"uri", doc.uri}, {"version", doc.version}, {"diagnostics", doc.diagnostics}})}}));
}

struct Server {
    Workspace workspace;
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<Json> messages;
    std::set<std::string> cancelled, pending;
    bool done = false, initialized = false, shutdown = false;
    unsigned revision = 0;

    // Only the worker touches documents or sends replies. The input thread can
    // cancel requests or invalidate obsolete diagnostics during frontend work.
    void enqueue(Json message) {
        std::lock_guard lock(mutex);
        if (message["method"].is(json_type_string)) {
            auto method = message["method"].text();
            if (method == "$/cancelRequest") {
                auto key = message["params"]["id"].dump();
                if (pending.contains(key)) cancelled.insert(key);
                return;
            }
            if (method.starts_with("textDocument/did") || method == "workspace/didChangeWatchedFiles") ++revision;
        }
        if (message.has("id")) pending.insert(message["id"].dump());
        messages.push_back(std::move(message));
        changed.notify_one();
    }

    Json handle(const std::string& method, const Json& params, const Json& id) {
        if (method == "initialize") {
            initialized = true;
            workspace.versioned_edits =
                params["capabilities"]["workspace"]["workspaceEdit"]["documentChanges"].yes();
            auto add_folder = [&](const Json& uri) {
                if (uri.is(json_type_string) && uri.text().starts_with("file:///")) {
                    const auto folder = file_path(uri.text());
                    if (folder != "/") workspace.folders.push_back(folder);
                }
            };
            auto folders = params["workspaceFolders"];
            for (size_t i = 0; i < folders.size(); ++i)
                add_folder(folders.at(i)["uri"]);
            if (!folders.size()) add_folder(params["rootUri"]);
            return obj({{"serverInfo", obj({{"name", "taipan-fang"}})},
                        {"capabilities",
                         obj({{"positionEncoding", "utf-16"},
                              {"textDocumentSync", obj({{"openClose", true}, {"change", 1}, {"save", true}})},
                              {"hoverProvider", true},
                              {"definitionProvider", true},
                              {"referencesProvider", true},
                              {"renameProvider", obj({{"prepareProvider", true}})},
                              {"semanticTokensProvider", obj({{"legend", legend()}, {"full", true}})},
                              {"codeLensProvider", obj({{"resolveProvider", false}})},
                              {"documentFormattingProvider", true},
                              {"completionProvider", obj({{"triggerCharacters", array({"."})}})}})}});
        }
        if (method == "shutdown") {
            shutdown = true;
            return Json();
        }
        if (method == "workspace/didChangeWatchedFiles") {
            auto changes = params["changes"];
            for (size_t i = 0; i < changes.size(); ++i)
                workspace.invalidate(file_path(changes.at(i)["uri"].text()));
            return Json();
        }
        auto td = params["textDocument"];
        auto uri = td["uri"].text();
        auto path = file_path(uri);
        auto& docs = workspace.documents;
        if (method == "textDocument/didOpen") {
            docs.insert_or_assign(path, Document{uri, td["text"].text(), td["version"].number()});
            workspace.invalidate(path);
            return Json();
        }
        auto it = docs.find(path);
        if (it == docs.end()) throw std::invalid_argument("document is not open");
        auto& doc = it->second;
        if (method == "textDocument/didClose") {
            doc.diagnostics = array();
            publish(doc);
            docs.erase(it);
            workspace.invalidate(path);
        } else if (method == "textDocument/didChange") {
            const auto version = td["version"].number();
            if (version <= doc.version) return Json();
            auto updates = params["contentChanges"];
            if (!updates.size()) throw std::invalid_argument("empty change");
            auto last = updates.at(updates.size() - 1);
            if (last.has("range")) throw std::invalid_argument("expected full document sync");
            doc.text = last["text"].text();
            doc.version = version;
            workspace.invalidate(path);
        } else if (method == "textDocument/didSave") {
            workspace.invalidate(path);
        } else {
            workspace.analyze(path, doc);
            if (method == "textDocument/semanticTokens/full") return semantic_tokens(doc);
            if (method == "textDocument/codeLens") return lenses(doc);
            if (method == "textDocument/references" || method == "textDocument/rename" ||
                method == "textDocument/prepareRename")
                return workspace.references(path, method, params, [&] {
                    std::lock_guard lock(mutex);
                    return cancelled.contains(id.dump());
                });
            return doc.query(method, params);
        }
        return Json();
    }

    void dispatch(const Json& msg) {
        if (!msg.raw()) {
            reject(Json(), -32700, "Parse error");
            return;
        }
        const auto id = msg["id"];
        bool request = msg.has("id");
        try {
            if (!msg["method"].is(json_type_string)) {
                if (!msg.has("result") && !msg.has("error")) reject(id, -32600, "Invalid Request");
                return;
            }
            const auto method = msg["method"].text();
            if (!request && !method.starts_with("textDocument/did") && method != "workspace/didChangeWatchedFiles")
                return;
            if (shutdown || (!initialized && method != "initialize")) {
                if (request)
                    reject(id, shutdown ? -32600 : -32002,
                           shutdown ? "Server shut down" : "Server not initialized");
                return;
            }
            if (request && method != "initialize" && method != "shutdown" && method != "textDocument/hover" &&
                method != "textDocument/definition" && method != "textDocument/completion" &&
                method != "textDocument/semanticTokens/full" && method != "textDocument/codeLens" &&
                method != "textDocument/references" && method != "textDocument/prepareRename" &&
                method != "textDocument/rename" && method != "textDocument/formatting") {
                reject(id, -32601, "Method not found");
                return;
            }
            auto result = handle(method, msg["params"], id);
            if (request) {
                std::lock_guard lock(mutex);
                if (cancelled.contains(id.dump()))
                    reject(id, -32800, "Request cancelled");
                else
                    send(obj({{"jsonrpc", "2.0"}, {"id", id}, {"result", result}}));
            }
        } catch (const std::exception& error) {
            if (request)
                reject(id, -32602, error.what());
            else
                std::cerr << "taipan-fang: " << error.what() << '\n';
        }
    }

    void run() {
        std::unique_lock lock(mutex);
        bool refresh = false;
        while (true) {
            if (messages.empty()) {
                if (done) break;
                if (!refresh || shutdown) {
                    changed.wait(lock, [&] { return done || !messages.empty(); });
                    continue;
                }
                if (changed.wait_for(lock, 60ms, [&] { return done || !messages.empty(); })) continue;
                const auto generation = revision;
                for (auto& [path, doc] : workspace.documents) {
                    if (!doc.dirty && !doc.unpublished) continue;
                    lock.unlock();
                    try {
                        workspace.analyze(path, doc);
                    } catch (const std::exception& e) {
                        std::cerr << "taipan-fang: " << e.what() << '\n';
                    }
                    lock.lock();
                    if (revision != generation) break;
                    lock.unlock();
                    publish(doc);
                    doc.unpublished = false;
                    lock.lock();
                }
                refresh = revision != generation;
                continue;
            }
            auto msg = std::move(messages.front());
            messages.pop_front();
            auto key = msg["id"].dump();
            bool skip = msg.has("id") && cancelled.contains(key);
            lock.unlock();
            if (skip)
                reject(msg["id"], -32800, "Request cancelled");
            else
                dispatch(msg);
            lock.lock();
            if (msg.has("id")) {
                pending.erase(key);
                cancelled.erase(key);
            } else
                refresh = true;
        }
    }
};
} // namespace
} // namespace fang

int main(int argc, char** argv) {
    using namespace fang;
    std::cin.tie(nullptr);
    Server server;
    for (int i = 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (arg == "--module-path" && i + 1 < argc)
            server.workspace.roots.push_back(argv[++i]);
        else if (arg == "--workspace" && i + 1 < argc)
            server.workspace.folders.emplace_back(argv[++i]);
        else if (arg != "--stdio") {
            std::cerr << "usage: taipan-fang [--stdio] [--workspace DIR] [--module-path DIR]...\n";
            return 2;
        }
    }
    std::thread worker([&] { server.run(); });
    try {
        while (auto body = read_message()) {
            try {
                auto msg = Json::parse(*body);
                if (msg["method"].is(json_type_string) && msg["method"].text() == "exit") break;
                server.enqueue(std::move(msg));
            } catch (const std::invalid_argument&) {
                server.enqueue(Json());
            }
        }
    } catch (const std::exception& e) {
        std::cerr << "taipan-fang: " << e.what() << '\n';
    }
    {
        std::lock_guard lock(server.mutex);
        server.done = true;
    }
    server.changed.notify_one();
    worker.join();
    return server.shutdown ? 0 : 1;
}
