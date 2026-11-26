#include "network/tcp_gateway.h"

#include <exception>
#include <iostream>

int main() {
  RequestProcessor processor;
  TcpGateway gateway(processor, 9000);

  try {
    std::cout << "Starting TCP gateway on 127.0.0.1:9000" << std::endl;
    gateway.run();
  } catch (const std::exception& error) {
    std::cerr << "TCP gateway error: " << error.what() << std::endl;
    return 1;
  }

  return 0;
}