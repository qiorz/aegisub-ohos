import { common } from '@kit.AbilityKit';
import { NativeLine, NativeStyle } from '../core/NativeTypes';
import { theme } from '../core/Theme';
import { collectFonts, FontRequirement } from '../core/ProjectBundlePlan';
import { exportBundle } from '../core/ProjectBundle';
import { fontLibrary } from './DeckTasks';

@Component
export struct ProjectBundlePanel {
  @StorageProp('mukeLight') light: boolean = false;
  script: string = '';
  docName: string = '';
  video: string = '';
  rows: NativeLine[] = [];
  styles: NativeStyle[] = [];
  close: (saved: boolean) => void = () => {};
  @State private fonts: FontRequirement[] = [];
  @State private collect: boolean = false;
  @State private copyVideo: boolean = false;
  @State private count: number = 0;
  @State private busy: boolean = false;
  @State private loading: boolean = true;
  @State private error: string = '';
  private live: boolean = false;

  aboutToAppear(): void { this.live = true; this.scan(); }
  aboutToDisappear(): void { this.live = false; }

  private async scan(): Promise<void> {
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const library = await fontLibrary(context.filesDir);
      if (!this.live) { return; }
      this.fonts = collectFonts(this.styles, this.rows, library.copies, library.names);
      this.count = this.fonts.reduce((sum: number, item: FontRequirement) => sum + item.slots.length, 0);
    } catch {
      if (!this.live) { return; }
      this.fonts = collectFonts(this.styles, this.rows, [], []);
      this.error = '字体库不可用，仅能导出字体需求清单';
    } finally { this.loading = false; }
  }

  private async pack(): Promise<void> {
    if (this.busy || this.loading) { return; }
    this.busy = true;
    this.error = '';
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const saved = await exportBundle(context, this.docName, { script: this.script, fonts: this.fonts,
        includeFonts: this.collect, video: this.copyVideo ? this.video : '' });
      if (saved && this.live) { this.close(true); }
    } catch (e) {
      const detail = (e as Error).message || '';
      this.error = /^[\u4e00-\u9fff]/.test(detail) ? detail : '打包失败，请检查空间、文件授权和目标名称';
    } finally { if (this.live) { this.busy = false; } }
  }

  @Builder
  option(text: string, selected: boolean, enabled: boolean, change: () => void) {
    Row({ space: 10 }) {
      Text(text).fontSize(13).lineHeight(19).fontColor(theme(this.light).text).layoutWeight(1)
      Toggle({ type: ToggleType.Switch, isOn: selected }).selectedColor(theme(this.light).accent)
        .onChange((value: boolean) => { if (selected !== value) { change(); } })
    }.width('100%').enabled(enabled && !this.busy).opacity(enabled ? 1 : 0.55)
  }

  build() {
    Scroll() {
      Column({ space: 12 }) {
        Row() {
          Text('工程打包').fontSize(20).fontWeight(FontWeight.Bold).fontColor(theme(this.light).text)
          Blank()
          Button('关闭').height(32).fontSize(13).backgroundColor(theme(this.light).button).fontColor(theme(this.light).text)
            .enabled(!this.busy).onClick(() => this.close(false))
        }.width('100%')
        Text(`${this.docName}  ·  ${this.rows.length} 行  /  ${this.styles.length} 个样式`)
          .fontSize(14).fontColor(theme(this.light).text).maxLines(2).textOverflow({ overflow: TextOverflow.Ellipsis })
        Text('ZIP 包含当前 ASS 文稿（保留内嵌附件）和字体清单。导出不会替代保存。')
          .fontSize(13).lineHeight(19).fontColor(theme(this.light).muted)
        Text(this.loading ? '正在检查字体…' : `字体需求  ${this.fonts.length}`)
          .fontSize(13).fontColor(theme(this.light).accent).width('100%')
        List({ space: 6 }) {
          ForEach(this.fonts, (item: FontRequirement) => {
            ListItem() {
              Row({ space: 8 }) {
                Text(item.family).fontSize(13).fontColor(theme(this.light).text).layoutWeight(1).maxLines(2)
                Text(item.source).fontSize(12).fontColor(item.slots.length ? theme(this.light).accent : theme(this.light).muted)
              }.width('100%')
            }
          }, (item: FontRequirement) => item.family)
        }.width('100%').height(Math.min(148, this.fonts.length * 42 + 16)).padding(10).backgroundColor(theme(this.light).base).borderRadius(8)
        this.option(`附带已授权的导入字体（${this.count} 个）`, this.collect, this.count > 0, () => { this.collect = !this.collect; })
        this.option('附带已授权的视频（不超过 512 MiB）', this.copyVideo, this.video.startsWith('file://'), () => {
          this.copyVideo = !this.copyVideo;
        })
        Text(this.error || '不会复制系统字体。请确认你有权分享字幕、附件及勾选的素材。较大视频请单独传输。')
          .fontSize(12).lineHeight(18).fontColor(this.error ? theme(this.light).error : theme(this.light).muted)
        Button(this.busy ? '正在打包，请稍候…' : '导出 ZIP').width('100%').height(40).fontSize(15)
          .backgroundColor(theme(this.light).accent).fontColor(theme(this.light).base)
          .enabled(!this.busy && !this.loading).onClick(() => this.pack())
      }.alignItems(HorizontalAlign.Start).padding(20)
    }.width('94%').constraintSize({ maxWidth: 490, maxHeight: '94%' }).backgroundColor(theme(this.light).panel).borderRadius(16)
  }
}
