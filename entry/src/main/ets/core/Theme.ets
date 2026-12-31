// Application chrome only. Never transform ASS colours, video or the waveform monitor.
class Palette {
  text: string;
  muted: string;
  subtle: string;
  accent: string;
  base: string;
  panel: string;
  bar: string;
  button: string;
  line: string;
  selection: string;
  grip: string;
  warning: string;
  error: string;
  time: string;
  style: string;
  actor: string;
  even: string;
  odd: string;

  constructor(light: boolean) {
    this.text = light ? '#182C40' : '#E8F0FA';
    this.muted = light ? '#50647A' : '#9CAFC7';
    this.subtle = light ? '#586A80' : '#889BAF';
    this.accent = light ? '#00685E' : '#44D5BD';
    this.base = light ? '#FFFFFF' : '#101927';
    this.panel = light ? '#F0F4F9' : '#1C2939';
    this.bar = light ? '#E5EDF5' : '#142131';
    this.button = light ? '#DAE6F1' : '#27374B';
    this.line = light ? '#BACBD8' : '#435264';
    this.selection = light ? '#B9ECE4' : '#1B454D';
    this.grip = light ? '#70879B' : '#657B91';
    this.warning = light ? '#895106' : '#FFD589';
    this.error = light ? '#A53119' : '#FFAC91';
    this.time = light ? '#334D66' : '#C5D5E7';
    this.style = light ? '#265987' : '#9CBFEB';
    this.actor = light ? '#714990' : '#BDA8E5';
    this.even = light ? '#FFFFFF' : '#111C2A';
    this.odd = light ? '#F5F8FB' : '#152131';
  }
}

const day = new Palette(true);
const night = new Palette(false);

export function theme(light: boolean): Palette {
  return light ? day : night;
}
