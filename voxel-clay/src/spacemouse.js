const TARGET_VIDS = [0x046d, 0x256f];
const TARGET_PIDS = [0xc626, 0xc62e, 0xc62f, 0xc631, 0xc632, 0xc633, 0xc635, 0xc638];

function signed8(value) {
  const v = value & 0xff;
  return v > 127 ? v - 256 : v;
}

function deadzone(value, limit = 0.06) {
  if (Math.abs(value) < limit) return 0;
  return Math.sign(value) * ((Math.abs(value) - limit) / (1 - limit));
}

function bytesFromReport(report) {
  if (report instanceof DataView) {
    return new Uint8Array(report.buffer, report.byteOffset, report.byteLength);
  }
  return new Uint8Array(report.buffer || report);
}

function isSpaceDevice(device) {
  return TARGET_VIDS.includes(device.vendorId) && TARGET_PIDS.includes(device.productId);
}

export class SpaceMouse {
  constructor(onAxes, onButton, onStatus) {
    this.onAxes = onAxes;
    this.onButton = onButton;
    this.onStatus = onStatus;
    this.device = null;
    this.previousButtons = 0;
    this.axes = { x: 0, y: 0, z: 0, rx: 0, ry: 0, rz: 0, buttons: 0 };
  }

  get supported() {
    return typeof navigator !== 'undefined' && !!navigator.hid;
  }

  async connect() {
    if (!this.supported) {
      throw new Error('WebHID недоступен. Откройте Chrome/Edge на localhost.');
    }

    let devices = await navigator.hid.getDevices();
    let device = devices.find(isSpaceDevice);

    if (!device) {
      devices = await navigator.hid.requestDevice({
        filters: TARGET_VIDS.map((vendorId) => ({ vendorId })),
      });
      device = devices.find(isSpaceDevice) || devices[0];
    }
    if (!device) throw new Error('SpaceNavigator не выбран.');

    if (device.opened) await device.close();
    await device.open();
    this.device = device;
    device.addEventListener('inputreport', (event) => this.handleReport(event));
    this.onStatus?.(`SpaceNavigator подключён: ${device.productName || '3D mouse'}`);
    return device;
  }

  handleReport(event) {
    const data = bytesFromReport(event.data);
    // WebHID includes the report ID as byte 0 when the device uses report IDs.
    const bytes = data.length >= 8 && data[0] !== 0 ? data.subarray(1) : data;
    if (bytes.length < 7) return;

    const raw = {
      x: signed8(bytes[0]),
      y: signed8(bytes[1]),
      z: signed8(bytes[2]),
      rx: signed8(bytes[3]),
      ry: signed8(bytes[4]),
      rz: signed8(bytes[5]),
    };
    this.axes = {
      x: deadzone(raw.x / 100),
      y: deadzone(raw.y / 100),
      z: deadzone(raw.z / 100),
      rx: deadzone(raw.rx / 100),
      ry: deadzone(raw.ry / 100),
      rz: deadzone(raw.rz / 100),
      buttons: bytes[6] || 0,
    };
    this.onAxes?.(this.axes, raw);

    const changed = this.axes.buttons ^ this.previousButtons;
    for (let bit = 0; bit < 2; bit += 1) {
      if (changed & (1 << bit) && this.axes.buttons & (1 << bit)) this.onButton?.(bit);
    }
    this.previousButtons = this.axes.buttons;
  }

  async disconnect() {
    if (this.device) {
      await this.device.close();
      this.device = null;
    }
  }
}
