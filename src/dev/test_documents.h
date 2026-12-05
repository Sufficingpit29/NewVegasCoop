// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.
// See test_documents.cpp.

#pragma once

#include <string>

namespace dev
{
    // TestDocuments=<folder> (empty = off): remember the test copy's own Documents folder
    void InstallTestDocuments(const std::string& folder);
    // after start-up (DeferredInit): point the game's save folder at <folder>\My Games\FalloutNV\ ; true if done
    bool ApplyTestSavePath();
    // TestAppData=<folder> (empty = off): the game's AppData\Local\FalloutNV (plugins.txt, load order) becomes
    // <folder>\FalloutNV\ ; for test copies that run without Mod Organizer. Call at plugin load.
    bool ApplyTestAppData(const std::string& folder);
    // the Documents folder in use (the test one if set)
    std::string DocumentsFolder();
}
