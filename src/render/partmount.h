// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.x: hanging an add-on part (tuning spoiler, rear badge, …) on a moving panel of a vehicle model – the trunk lid,
 * the tailgate – so that it swings open with it.
 *
 * The part is built where it belongs on the closed car, in the space of a reference group (the tuning kit's root,
 * body space).  `mountOnPivot` works out where that is in the pivot's own space **with the panel closed** (the pivot
 * is put to its closed pose for the measure and back after it, so a lid that is open while the kit is rebuilt does
 * not tilt the part) and moves the part under the pivot.  Whoever mounts it removes it again (`removeFromParent`)
 * before the next rebuild: the pivot belongs to the model, not to the kit.
 */
#pragma once

#include <memory>

#include "engine/engine.h"

namespace fs {

/** Move `part` (placed in `ref`'s local space) under `pivot` keeping its place with the pivot in its closed pose. */
inline void mountOnPivot(const ObjectPtr& part, Object3D& ref, const std::shared_ptr<Group>& pivot, const Vector3& closedPos,
                         const Quaternion& closedQuat) {
  if (!part || !pivot) return;
  const Vector3 nowPos = pivot->position;
  const Quaternion nowQuat = pivot->quaternion;
  pivot->position.copy(closedPos);
  pivot->quaternion.copy(closedQuat);

  // the topmost ancestor of both: its matrices are brought up to date in one go
  Object3D* top = &ref;
  while (top->parent) top = top->parent;
  top->updateMatrixWorld(true);
  part->updateMatrix();

  Matrix4 rel = pivot->matrixWorld.clone().invert();
  rel.multiply(ref.matrixWorld).multiply(part->matrix);
  Vector3 p, s;
  Quaternion q;
  rel.decompose(p, q, s);

  part->removeFromParent();
  part->position.copy(p);
  part->quaternion.copy(q);
  part->scale.copy(s);
  pivot->add(part);

  pivot->position.copy(nowPos);
  pivot->quaternion.copy(nowQuat);
  top->updateMatrixWorld(true);
}

}  // namespace fs
