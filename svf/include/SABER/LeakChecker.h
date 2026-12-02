//===- LeakChecker.h -- Memory leak detector --------------------------------//
//
//                     SVF: Static Value-Flow Analysis
//
// Copyright (C) <2013-2026>  <Yulei Sui>
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU Affero General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU Affero General Public License for more details.
//
// You should have received a copy of the GNU Affero General Public License
// along with this program.  If not, see <http://www.gnu.org/licenses/>.
//
//===----------------------------------------------------------------------===//

#ifndef INCLUDE_SABER_LEAKCHECKER_H_
#define INCLUDE_SABER_LEAKCHECKER_H_

#include "SABER/SrcSnkDDA.h"

namespace SVF
{

class LeakChecker : public SrcSnkDDA
{
public:
    void initSrcs() override;
    void initSnks() override;
    bool isSourceLikeFun(const FunObjVar* fun) override;
    bool isSinkLikeFun(const FunObjVar* fun) override;

protected:
    void reportBug() override;
    void testsValidation();
    void validateSuccessTests(const FunObjVar* fun);
    void validateExpectedFailureTests(const FunObjVar* fun);

    inline const CallICFGNode* getSrcCSID(NodeID src) const
    {
        auto it = srcToCS.find(src);
        assert(it != srcToCS.end() && "source node not at a callsite??");
        return it->second;
    }
    Map<NodeID, const CallICFGNode*> srcToCS;
};

} // End namespace SVF

#endif /* INCLUDE_SABER_LEAKCHECKER_H_ */
