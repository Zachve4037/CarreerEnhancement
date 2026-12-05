#include "network/tcp_gateway.h"

#include <charconv>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <string_view>
#include <utility>

int main() {
    const char* account_text = std::getenv("MATCHING_ENGINE_ACCOUNT_ID");
    const char* account_secret = std::getenv("MATCHING_ENGINE_ACCOUNT_TOKEN");
    if (account_text == nullptr || account_secret == nullptr || *account_secret == '\0') {
        std::cerr << "Set MATCHING_ENGINE_ACCOUNT_ID and MATCHING_ENGINE_ACCOUNT_TOKEN "
                     "before starting the gateway.\\n";
        return 2;
    }

    AccountId account_id{};
    const std::string_view text{account_text};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), account_id);
    if (error != std::errc{} || end != text.data() + text.size() || account_id == 0) {
        std::cerr << "MATCHING_ENGINE_ACCOUNT_ID must be a positive integer.\\n";
        return 2;
    }

    GatewayConfig config;
    config.account_credentials.emplace(account_id, account_secret);

    RequestProcessor processor;
    TcpGateway gateway(processor, 9000, std::move(config));

    try {
        std::cout << "Starting non-blocking TCP gateway on 127.0.0.1:9000" << std::endl;
        gateway.run();
    } catch (const std::exception& error) {
        std::cerr << "TCP gateway error: " << error.what() << std::endl;
        return 1;
    }
    return 0;
}
