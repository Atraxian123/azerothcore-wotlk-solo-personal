/*
 * This file is part of the AzerothCore Project. See AUTHORS file for Copyright information
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "TileAssembler.h"

int main(int argc, char* argv[])
{
    std::string src = "Buildings";
    std::string dest = "vmaps";
    unsigned int threads = std::thread::hardware_concurrency();
    bool force = false;

    // [--threads <N>] [<raw data dir> [<vmap dest dir>]]
    std::vector<std::string> positional;
    bool badArguments = false;
    for (int i = 1; i < argc; ++i)
    {
        if (strcmp(argv[i], "--threads") == 0)
        {
            if (i + 1 >= argc)
            {
                badArguments = true;
                break;
            }
            threads = static_cast<unsigned int>(std::max(0, atoi(argv[++i])));
        }
        else if (strcmp(argv[i], "--force") == 0)
            force = true;
        else
            positional.emplace_back(argv[i]);
    }

    if (badArguments || positional.size() > 2)
    {
        std::cout << "usage: " << argv[0] << " [--threads <N>] [--force] <raw data dir> <vmap dest dir>" << std::endl;
        std::cout << "  --threads <N> : number of worker threads (default: number of hardware threads)" << std::endl;
        std::cout << "  --force       : convert every model again, even if its .vmo is newer than the raw model" << std::endl;
        return 1;
    }

    if (positional.size() > 0)
        src = positional[0];
    if (positional.size() > 1)
        dest = positional[1];

    threads = std::max(1u, threads);

    std::cout << "using " << src << " as source directory and writing output to " << dest << std::endl;

    VMAP::TileAssembler* ta = new VMAP::TileAssembler(src, dest);
    ta->SetThreads(threads);
    ta->SetForce(force);

    if (!ta->convertWorld2())
    {
        std::cout << "exit with errors" << std::endl;
        delete ta;
        return 1;
    }

    delete ta;
    std::cout << "Ok, all done" << std::endl;
    return 0;
}
