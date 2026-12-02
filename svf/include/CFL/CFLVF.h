//===----- CFLVF.h -- CFL Value-Flow Client--------------//
//
//                     SVF: Static Value-Flow Analysis
//
// Copyright (C) <2013->  <Yulei Sui>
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
 * CFLVF.h
 *
 *  Created on: September 5, 2022
 *      Author: Pei Xu
 */

#ifndef INCLUDE_CFL_CFLVF_H_
#define INCLUDE_CFL_CFLVF_H_


#include "CFL/CFLBase.h"
#include "MemoryModel/PTATY.h"

#include <memory>

namespace SVF
{

class PAG;
class SrcSnkDDA;

class CFLVF : public CFLBase
{

public:
    CFLVF(PAG* pag);
    ~CFLVF();

    /// Parameter Checking
    virtual void checkParameter();

    /// Initialize the grammar, graph, solver
    virtual void initialize();

    /// Print grammar and graph
    virtual void finalize();

    /// Build CFLGraph via VFG
    void buildCFLGraph();

private:
    /// The value-flow graph as SABER builds it (full, with dereference
    /// direct edges and strong-update stores' indirect in-edges removed).
    std::unique_ptr<SrcSnkDDA> vfg;
};

} // End namespace SVF

#endif /* INCLUDE_CFL_CFLVF_H_*/
