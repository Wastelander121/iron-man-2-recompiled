#pragma once

#include <filesystem>
#include <string>

namespace saves_test {

void RunSavePersistenceTests();

// The side of a forced-exit scenario that is ended: refuses any folder that is not an isolated temporary one.
int RunSaveChild(const std::filesystem::path& root, const std::string& scenario);

}  // namespace saves_test
