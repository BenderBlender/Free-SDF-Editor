#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "agent_session.h"
#include "agent_json.h"

#include <fcntl.h>
#include <io.h>
#include <windows.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace {

std::string read_text_file_or_inline(const std::string& val) {
    if (!val.empty() && val.front() == '@') {
        std::ifstream f(val.substr(1), std::ios::binary);
        if (f) return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    }
    return val;
}

int run_mcp_worker(sdf_studio::agent::AgentSession& session) {
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    std::ios::sync_with_stdio(false);

    std::string line;
    while (std::getline(std::cin, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;

        sdf_studio::agent::JsonValue req{};
        std::string jerr;
        sdf_studio::agent::JsonValue resp = sdf_studio::agent::JsonValue::object();
        if (!sdf_studio::agent::parse_json(line, req, &jerr)) {
            resp.set("ok", sdf_studio::agent::JsonValue::boolean(false));
            resp.set("error", sdf_studio::agent::JsonValue::string("Malformed NDJSON request: " + jerr));
        } else {
            const auto* idv = req.get("id");
            const std::string cmd = req.str("command");
            const sdf_studio::agent::JsonValue* args = req.get("args");
            sdf_studio::agent::JsonValue empty_args = sdf_studio::agent::JsonValue::object();
            resp = session.dispatch(cmd, args ? *args : empty_args);
            if (idv) resp.set("id", *idv);
        }
        const std::string out_line = sdf_studio::agent::dump_json(resp, false) + "\n";
        std::fwrite(out_line.data(), 1u, out_line.size(), stdout);
        std::fflush(stdout);
        if (resp.flag("should_exit", false)) break;
    }
    session.release_gpu();
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    _setmode(_fileno(stdout), _O_BINARY);
    try {
        sdf_studio::agent::AgentSession session;
        bool worker_mode = false;
        std::string command;
        std::string json_payload = "{}";
        std::string doc_path;
        std::string out_path;
        bool pretty = true;

        for (int i = 1; i < argc; ++i) {
            const std::string a = argv[i];
            if (a == "--mcp-worker") {
                worker_mode = true;
            } else if (a == "--workspace" && i + 1 < argc) {
                session.set_workspace_root(argv[++i]);
            } else if (a == "--compact") {
                pretty = false;
            } else if (a == "--json" && i + 1 < argc) {
                json_payload = read_text_file_or_inline(argv[++i]);
            } else if ((a == "--doc" || a == "--path") && i + 1 < argc) {
                doc_path = argv[++i];
            } else if (a == "--out" && i + 1 < argc) {
                out_path = argv[++i];
            } else if (a == "call" && i + 1 < argc) {
                command = argv[++i];
            } else if (!a.empty() && a.front() != '-' && command.empty()) {
                command = a;
            }
        }

        if (worker_mode) {
            return run_mcp_worker(session);
        }

        if (command.empty()) {
            std::fprintf(stderr,
                "Usage: sdf_studio_cli [--workspace <dir>] --mcp-worker\n"
                "   or: sdf_studio_cli [--workspace <dir>] call <tool_name> --json <json|@file> [--compact]\n"
                "   or: sdf_studio_cli inspect|qa|render|export-obj|kitbash-list|hot-reload --doc <path> [--out <path>]\n");
            return 2;
        }

        // Friendly CLI aliases
        if (command == "inspect") command = "studio_doc_open_inspect";
        else if (command == "qa") command = "studio_qa";
        else if (command == "render") command = "studio_render";
        else if (command == "export-obj") command = "studio_export_obj";
        else if (command == "kitbash-list") command = "studio_kitbash_list";
        else if (command == "hot-reload") command = "studio_hot_reload";

        sdf_studio::agent::JsonValue args{};
        std::string jerr;
        if (!sdf_studio::agent::parse_json(json_payload, args, &jerr)) {
            std::fprintf(stderr, "Invalid --json input: %s\n", jerr.c_str());
            return 2;
        }
        if (!args.is_object()) args = sdf_studio::agent::JsonValue::object();
        if (!doc_path.empty() && !args.contains("path")) {
            args.set("path", sdf_studio::agent::JsonValue::string(doc_path));
        }
        if (!out_path.empty()) {
            if (command == "studio_export_obj" && !args.contains("out_obj_path")) {
                args.set("out_obj_path", sdf_studio::agent::JsonValue::string(out_path));
            } else if (command == "studio_render" && !args.contains("out_dir")) {
                args.set("out_dir", sdf_studio::agent::JsonValue::string(out_path));
            }
        }

        const auto res = session.dispatch(command, args);
        const std::string out_str = sdf_studio::agent::dump_json(res, pretty) + "\n";
        std::fwrite(out_str.data(), 1u, out_str.size(), stdout);
        std::fflush(stdout);
        return res.flag("ok", false) ? 0 : 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "sdf_studio_cli fatal error: %s\n", e.what());
        return 1;
    }
}
