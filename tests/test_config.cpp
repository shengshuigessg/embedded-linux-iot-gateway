#include <string>
#include <cstdlib>
#include <iostream>
#include "config/Config.h"

int failureCount = 0;

void check(bool condition, const std::string& name) {
    if(!condition) {
        std::cerr << "Test failed: " << name << std::endl;
        ++failureCount;
    }
}

int main(){
    Config config;

    bool result = config.load("config_no_real.json");
    check(result == false, "load config_no_real.json");
    check(config.gatewayName() == "linux-gateway", "gatewayName");
    check(!config.lastError().empty(), "lastError");

    if(failureCount == 0){
        return EXIT_SUCCESS;
    }

    return EXIT_FAILURE;
}
