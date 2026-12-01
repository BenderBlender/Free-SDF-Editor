const TARGET_VID = 0x056a;
const TARGET_PID = 0x0358;

function bytesFromReport(report) {
  if (report instanceof DataView) {
    return new Uint8Array(report.buffer, report.byteOffset, report.byteLength);
  }
  return new Uint8Array(report.buffer || report);
}

export class WacomPen {
  constructor(onPressure, onStatus) {
    this.onPressure = onPressure;
    this.onStatus = onStatus;
    this.device = null;
    this.channel = 3; // report 0xD5: word 3 is the first plausible pressure field
    this.lastWords = [];
    this.lastRaw = 0;
  }

  get supported() {
    return typeof navigator !== 'undefined' && !!navigator.hid;
  }

  async connect() {
    if (!this.supported) throw new Error('WebHID недоступен. Используйте Chrome/Edge на localhost.');

    let devices = await navigator.hid.getDevices();
    let device = devices.find((d) => d.vendorId === TARGET_VID && d.productId === TARGET_PID);

    if (!device) {
      devices = await navigator.hid.requestDevice({ filters: [{ vendorId: TARGET_VID }] });
      device = devices.find((d) => d.vendorId === TARGET_VID && d.productId === TARGET_PID) || devices[0];
    }
    if (!device) throw new Error('Wacom-устройство не выбрано.');

    if (device.opened) await device.close();
    await device.open();
    this.device = device;
    device.addEventListener('inputreport', (event) => this.handleReport(event));
    this.onStatus?.(`Wacom подключён: ${device.productName || 'Tablet'}`);
    return device;
  }

  setChannel(index) {
    this.channel = Math.max(0, Math.min(12, Number(index) || 0));
    return this.channel;
  }

  handleReport(event) {
    const data = bytesFromReport(event.data);
    if (data.length < 12) return;

    const words = [];
    for (let offset = 1; offset + 1 < data.length; offset += 2) {
      words.push(data[offset] | (data[offset + 1] << 8));
    }
    this.lastWords = words;
    this.lastRaw = words[this.channel] || 0;

    const normalized = Math.max(0, Math.min(1, this.lastRaw / 4095));
    this.onPressure?.(normalized, { raw: this.lastRaw, words });
  }

  async disconnect() {
    if (this.device) {
      await this.device.close();
      this.device = null;
    }
  }
}
