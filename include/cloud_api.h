#pragma once

#include <string>

class CloudApiClient {
public:
    explicit CloudApiClient(std::string baseUrl);
    ~CloudApiClient();

    CloudApiClient(const CloudApiClient&) = delete;
    CloudApiClient& operator=(const CloudApiClient&) = delete;

    bool isReady() const;
    bool registerUser(const std::string& name, const std::string& email,
                      std::string& uniqueId, std::string& error);
    bool startHost(const std::string& uniqueId, std::string& sessionCode,
                   std::string& error);
    bool getStats(int& totalSessions, int& averageDurationSeconds, std::string& error);

private:
    bool ready_;
    std::string baseUrl_;

    bool request(const std::string& method, const std::string& path,
                 const std::string& body, std::string& response,
                 std::string& error) const;
};