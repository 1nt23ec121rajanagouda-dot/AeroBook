#include "cli/cli_app.hpp"

#include <iostream>

int main(int argc, char** argv) {
  try {
    return aerobook::cli::runCli(argc, argv);
  } catch (const std::exception& ex) {
    std::cerr << "Error: " << ex.what() << "\n";
    return 1;
  }
}
