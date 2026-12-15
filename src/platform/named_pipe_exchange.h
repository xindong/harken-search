#pragma once
#include <string>
namespace Platform {
bool ExchangeNamedPipeLine(const std::string& pipeName, const std::string& request,
                           std::string& response, unsigned waitMilliseconds);
bool SetStandardStreamsBinary();
}
