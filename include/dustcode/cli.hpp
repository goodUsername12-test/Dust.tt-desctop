#pragma once

#include "dustcode/config.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace dustcode {

struct CliOptions {
    std::string subcommand;  // "", "chat", "login", "logout", "status", "agents", "help", "version"
    std::string workspace_id;
    std::string api_key;
    std::string oauth_token;
    std::string region;
    std::string custom_api_url;
    std::string agent;
    std::string message;
    std::string conversation_id;
    std::filesystem::path workdir = std::filesystem::current_path();
    std::optional<ApprovalMode> approval_override;
    std::optional<bool> allow_outside_override;
    bool json_output = false;
    bool show_thoughts = false;
};

int run_cli(int argc, char** argv);

}  // namespace dustcode
