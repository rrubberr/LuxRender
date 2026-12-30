/***************************************************************************
 *   Copyright (C) 1998-2026 by authors (see AUTHORS.txt)                  *
 *                                                                         *
 *   This file is part of LuxRender.                                       *
 *                                                                         *
 *   LuxRender is free software; you can redistribute it and/or modify     *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 3 of the License, or     *
 *   any later version.                                                    *
 *                                                                         *
 *   LuxRender is distributed in the hope that it will be useful,          *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the          *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program. If not, see <http://www.gnu.org/licenses/>   *
 *                                                                         *
 *   This project is based on PBRT; see <http://www.pbrt.org>              *
 ***************************************************************************/

#ifndef LUX2_TRANSFORM_STACK_H
#define LUX2_TRANSFORM_STACK_H

#include "core/math/transform.h"

#include <map>
#include <string>
#include <vector>

namespace lux2
{

class TransformStack
{
  public:
    TransformStack() = default;

    // The current object-to-world transform.
    const Transform &
    current() const
    {
        return current_;
    }

    // Post multiply the current transform
    // (Translate/Rotate/Scale/Concat/LookAt).
    void
    postMultiply(const Transform &t)
    {
        current_ = current_ * t;
    }

    // Replace the current transform.
    void
    set(const Transform &t)
    {
        current_ = t;
    }

    void
    identity()
    {
        current_ = Transform();
    }

    // TransformBegin/End.
    void
    push()
    {
        stack_.push_back(current_);
    }
    void
    pop()
    {
        if (!stack_.empty())
            {
                current_ = stack_.back();
                stack_.pop_back();
            }
    }

    // CoordinateSystem / CoordSysTransform.
    void
    nameCoordinateSystem(const std::string &name)
    {
        named_[name] = current_;
    }
    bool
    useCoordinateSystem(const std::string &name)
    {
        auto it = named_.find(name);
        if (it == named_.end())
            return false;
        current_ = it->second;
        return true;
    }

  private:
    Transform current_;
    std::vector<Transform> stack_;
    std::map<std::string, Transform> named_;
};

} // namespace lux2

#endif // LUX2_TRANSFORM_STACK_H
