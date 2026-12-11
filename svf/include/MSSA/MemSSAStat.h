//===- MemSSAStat.h -- Statistics of SVFG---------------------------------------//
//
//                     SVF: Static Value-Flow Analysis
//
// Copyright (C) <2013-2017>  <Yulei Sui>
//

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU Affero General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU Affero General Public License for more details.

// You should have received a copy of the GNU Affero General Public License
// along with this program.  If not, see <http://www.gnu.org/licenses/>.
//
//===----------------------------------------------------------------------===//

/*
 * @file: MemSSAStat.h
 * @author: yesen
 * @date: 10/12/2013
 * @version: 1.0
 *
 * Statistics of memory SSA.
 */

#ifndef MSSA_MEMSSASTAT_H_
#define MSSA_MEMSSASTAT_H_

#include "Util/PTAStat.h"

namespace SVF
{

class MemSSA;

class MemSSAStat : public PTAStat
{

public:
    static const char* TotalTimeOfConstructMemSSA;	///< Total time for constructing memory SSA
    static const char* TimeOfGeneratingMemRegions;	///< Time for allocating regions
    static const char* TimeOfCreateMUCHI;	///< Time for generating mu/chi for load/store/calls
    static const char* TimeOfInsertingPHI;	///< Time for inserting phis
    static const char* TimeOfSSARenaming;	///< Time for SSA rename

    static const char* NumOfMaxRegion;	///< Number of max points-to set in region.
    static const char* NumOfAveragePtsInRegion;	///< Number of average points-to set in region.
    static const char* NumOfMemRegions;	///< Number of memory regions
    static const char* NumOfEntryChi;	///< Number of function entry chi
    static const char* NumOfRetMu;	///< Number of function return mu
    static const char* NumOfCSChi;	///< Number of call site chi
    static const char* NumOfCSMu;	///< Number of call site mu
    static const char* NumOfLoadMu;	///< Number of load mu
    static const char* NumOfStoreChi;	///< Number of store chi
    static const char* NumOfMSSAPhi;	///< Number of mssa phi

    static const char* NumOfFunHasEntryChi;	///< Number of functions which have entry chi
    static const char* NumOfFunHasRetMu;	///< Number of functions which have return mu
    static const char* NumOfCSHasChi;	///< Number of call sites which have chi
    static const char* NumOfCSHasMu;	///< Number of call sites which have mu
    static const char* NumOfLoadHasMu;	///< Number of loads which have mu
    static const char* NumOfStoreHasChi;	///< Number of stores which have chi
    static const char* NumOfBBHasMSSAPhi;	///< Number of basic blocks which have mssa phi

    MemSSAStat(MemSSA*);

    virtual ~MemSSAStat()
    {

    }
    virtual void performStat() override;

    virtual void printStat(std::string str = "") override;

private:
    MemSSA* mssa;
};


} // End namespace SVF

#endif /* MSSA_MEMSSASTAT_H_ */
