import * as THREE from 'three';

const tmpPoint = new THREE.Vector3();
const tmpRest = new THREE.Vector3();
const tmpDir = new THREE.Vector3();
const tmpSegment = new THREE.Vector3();
const tmpClosest = new THREE.Vector3();
const tmpRotation = new THREE.Quaternion();
const tmpBlend = new THREE.Quaternion();
const tmpPivot = new THREE.Vector3();
const tmpNormal = new THREE.Vector3();

function distanceToSegment(point, start, end) {
  tmpSegment.copy(end).sub(start);
  const lengthSq = tmpSegment.lengthSq();
  if (lengthSq < 1e-9) return point.distanceTo(start);
  const t = THREE.MathUtils.clamp(tmpPoint.copy(point).sub(start).dot(tmpSegment) / lengthSq, 0, 1);
  tmpClosest.copy(start).addScaledVector(tmpSegment, t);
  return point.distanceTo(tmpClosest);
}

function boneFrame(node, bone) {
  node.group.updateWorldMatrix(true, false);
  const head = node.group.worldToLocal(bone.head.clone());
  const tail = node.group.worldToLocal(bone.head.clone().add(bone.direction));
  const restHead = node.group.worldToLocal(bone.head.clone());
  const restTail = node.group.worldToLocal(bone.head.clone().add(bone.restDirection));

  const direction = tail.clone().sub(head);
  const restDirection = restTail.clone().sub(restHead);
  if (direction.lengthSq() < 1e-9 || restDirection.lengthSq() < 1e-9) return null;

  const quaternion = new THREE.Quaternion().setFromUnitVectors(
    restDirection.clone().normalize(),
    direction.clone().normalize(),
  );
  return { head, tail, quaternion };
}

export function applySkinningToNode(node, rig) {
  if (!node?.fields?.length || !rig) return;

  const bones = rig.bones.filter((bone) => bone.nodes.includes(node));
  for (const field of node.fields) {
    const position = field.geometry.getAttribute('position');
    const normal = field.geometry.getAttribute('normal');
    if (!position) continue;

    const count = Math.min(position.count, field.geometry.drawRange.count);
    if (!field.userData.restPositions || field.userData.restCount !== count) {
      field.userData.restPositions = Float32Array.from(position.array.subarray(0, count * 3));
      field.userData.restNormals = normal ? Float32Array.from(normal.array.subarray(0, count * 3)) : null;
      field.userData.restCount = count;
    }

    if (!bones.length) {
      position.array.set(field.userData.restPositions.subarray(0, count * 3), 0);
      if (normal && field.userData.restNormals) normal.array.set(field.userData.restNormals.subarray(0, count * 3), 0);
      position.needsUpdate = true;
      if (normal) normal.needsUpdate = true;
      continue;
    }

    const frames = bones.map((bone) => boneFrame(node, bone)).filter(Boolean);
    if (!frames.length) continue;

    for (let i = 0; i < count; i += 1) {
      const offset = i * 3;
      tmpRest.set(
        field.userData.restPositions[offset],
        field.userData.restPositions[offset + 1],
        field.userData.restPositions[offset + 2],
      );

      if (frames.length === 1) {
        const frame = frames[0];
        tmpPivot.copy(frame.head);
        tmpRotation.copy(frame.quaternion);
      } else {
        let total = 0;
        tmpBlend.set(0, 0, 0, 0);
        tmpPivot.set(0, 0, 0);
        for (const frame of frames) {
          const distance = distanceToSegment(tmpRest, frame.head, frame.tail);
          const weight = 1 / Math.pow(distance * distance + 0.0004, 2);
          total += weight;
          tmpPivot.addScaledVector(frame.head, weight);
          const q = frame.quaternion;
          if (q.w < 0) tmpBlend.x -= q.x, tmpBlend.y -= q.y, tmpBlend.z -= q.z, tmpBlend.w -= q.w;
          else tmpBlend.x += q.x, tmpBlend.y += q.y, tmpBlend.z += q.z, tmpBlend.w += q.w;
        }
        if (total <= 0) continue;
        tmpPivot.divideScalar(total);
        tmpBlend.normalize();
        tmpRotation.copy(tmpBlend);
      }

      tmpDir.copy(tmpRest).sub(tmpPivot).applyQuaternion(tmpRotation).add(tmpPivot);
      position.array[offset] = tmpDir.x;
      position.array[offset + 1] = tmpDir.y;
      position.array[offset + 2] = tmpDir.z;

      if (normal && field.userData.restNormals) {
        tmpNormal.set(
          field.userData.restNormals[offset],
          field.userData.restNormals[offset + 1],
          field.userData.restNormals[offset + 2],
        ).applyQuaternion(tmpRotation);
        normal.array[offset] = tmpNormal.x;
        normal.array[offset + 1] = tmpNormal.y;
        normal.array[offset + 2] = tmpNormal.z;
      }
    }

    position.needsUpdate = true;
    if (normal) normal.needsUpdate = true;
    field.computeLineDistances?.();
  }
}
