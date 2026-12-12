#ifndef THREAD_UTILS_H
#define THREAD_UTILS_H

#include <string>
#include <vector>

bool pinThreadToCpu(int cpu, std::string* err = nullptr);
bool setNumaNode(int node, std::string* err = nullptr);

std::vector<int> parseCpuList(const std::string& s, std::string* err = nullptr);
std::vector<int> defaultCpuList(size_t threads, bool spread);

#endif // THREAD_UTILS_H
