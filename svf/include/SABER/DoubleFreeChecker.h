//===- DoubleFreeChecker.h -- Double free detector --------------------------//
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

#ifndef INCLUDE_SABER_DOUBLEFREECHECKER_H_
#define INCLUDE_SABER_DOUBLEFREECHECKER_H_

#include "SABER/LeakChecker.h"

namespace SVF
{

class DoubleFreeChecker : public LeakChecker
{
protected:
    void reportBug() override;
    void testsValidation();
    void validateSuccessTests(const FunObjVar* fun);
    void validateExpectedFailureTests(const FunObjVar* fun);
};

} // End namespace SVF

#endif /* INCLUDE_SABER_DOUBLEFREECHECKER_H_ */
