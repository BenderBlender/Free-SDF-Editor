import * as THREE from 'three';

export class SkeletonRig {
  constructor(scene3d, nodeScene) {
    this.scene3d = scene3d;
    this.nodeScene = nodeScene;
    this.group = new THREE.Group();
    this.group.name = 'Skeleton';
    scene3d.add(this.group);

    this.bones = [];
    this.lineSegments = null;
    this.jointMeshes = [];
    this.visible = true;

    this.defineBones();
    this.buildVisuals();
  }

  defineBones() {
    const add = (id, name, head, tail, nodeIds = []) => {
      const h = new THREE.Vector3(...head);
      const t = new THREE.Vector3(...tail);
      const bone = {
        id,
        name,
        head: h,
        restDirection: t.clone().sub(h),
        direction: t.clone().sub(h),
        angle: 0,
        axis: 'z',
        nodeIds,
        nodes: nodeIds.map((nodeId) => this.nodeScene.find(nodeId)).filter(Boolean),
        baseRotations: new Map(),
      };
      for (const node of bone.nodes) bone.baseRotations.set(node.id, node.group.rotation.clone());
      this.bones.push(bone);
    };

    const ids = (side) => ({
      arm: this.nodeScene.nodes.find((n) => n.name === `Рука ${side}`)?.id,
      shoulder: this.nodeScene.nodes.find((n) => n.name === `Плечо ${side}`)?.id,
      claw: this.nodeScene.nodes.find((n) => n.name === `Клешня ${side}`)?.id,
    });

    for (const side of ['L', 'R']) {
      const sign = side === 'L' ? -1 : 1;
      const { arm, shoulder, claw } = ids(side);
      const bound = [arm, shoulder, claw].filter(Boolean);
      add(`shoulder.${side}`, `Плечо ${side}`, [sign * 0.48, 0.55, 0], [sign * 0.68, 0.3, 0], bound);
      add(`elbow.${side}`, `Локоть ${side}`, [sign * 0.68, 0.3, 0], [sign * 0.72, 0.02, 0], [shoulder, claw].filter(Boolean));
      add(`wrist.${side}`, `Кисть ${side}`, [sign * 0.72, 0.02, 0], [sign * 0.74, -0.22, 0], [claw].filter(Boolean));
    }
  }

  clearVisuals() {
    if (this.lineSegments) {
      this.group.remove(this.lineSegments);
      this.lineSegments.geometry.dispose();
      this.lineSegments.material.dispose();
      this.lineSegments = null;
    }
    const geometries = new Set();
    for (const joint of this.jointMeshes) {
      this.group.remove(joint);
      geometries.add(joint.geometry);
    }
    for (const geometry of geometries) geometry.dispose();
    this.jointMeshes = [];
  }

  buildVisuals() {
    this.clearVisuals();
    const positions = new Float32Array(this.bones.length * 6);
    const geometry = new THREE.BufferGeometry();
    geometry.setAttribute('position', new THREE.BufferAttribute(positions, 3));
    this.lineSegments = new THREE.LineSegments(
      geometry,
      new THREE.LineBasicMaterial({ color: 0x2f6df6, transparent: true, opacity: 0.9 }),
    );
    this.group.add(this.lineSegments);

    const jointGeometry = new THREE.SphereGeometry(0.028, 12, 8);
    const jointMaterial = new THREE.MeshBasicMaterial({ color: 0x2f6df6 });
    for (const bone of this.bones) {
      const joint = new THREE.Mesh(jointGeometry, jointMaterial);
      joint.position.copy(bone.head);
      this.group.add(joint);
      this.jointMeshes.push(joint);
    }
    this.updateVisuals();
  }

  setVisible(on) {
    this.visible = on;
    this.group.visible = on;
  }

  getBone(id) {
    return this.bones.find((bone) => bone.id === id) || null;
  }

  setAngle(id, degrees) {
    const bone = this.getBone(id);
    if (!bone) return;
    bone.angle = THREE.MathUtils.degToRad(degrees);
    const quaternion = new THREE.Quaternion().setFromAxisAngle(
      bone.axis === 'x' ? new THREE.Vector3(1, 0, 0) : new THREE.Vector3(0, 0, 1),
      bone.angle,
    );
    bone.direction.copy(bone.restDirection).applyQuaternion(quaternion);

    // Geometry follows the bones through volume-preserving skinning instead of
    // rotating whole node groups. This keeps the clay editable in rest space.
    this.onPoseChanged?.(this);
    this.updateVisuals();
  }

  updateVisuals() {
    const attribute = this.lineSegments.geometry.getAttribute('position');
    this.bones.forEach((bone, index) => {
      const tail = bone.head.clone().add(bone.direction);
      attribute.setXYZ(index * 2, bone.head.x, bone.head.y, bone.head.z);
      attribute.setXYZ(index * 2 + 1, tail.x, tail.y, tail.z);
    });
    attribute.needsUpdate = true;
    this.lineSegments.geometry.computeBoundingSphere();
  }
}
