import { theme } from '../core/Theme';
import { url, util } from '@kit.ArkTS';
import { common } from '@kit.AbilityKit';
import { privacyManager } from '@kit.AppGalleryKit';

// The store can update its statement independently of the bundled offline text.
function hostedStatement(): string {
  try {
    const info = privacyManager.getAppPrivacyMgmtInfo();
    if (info.type !== privacyManager.AppPrivacyMgmtType.FULL_MODE) { return ''; }
    for (const link of info.privacyInfo) {
      if (link.type !== privacyManager.AppPrivacyLinkType.PRIVACY_STATEMENT_LINK) { continue; }
      const parsed = url.URL.parseURL(link.url);
      if (parsed.protocol === 'https:' && parsed.hostname && !parsed.username && !parsed.password) {
        return link.url;
      }
    }
  } catch {
    // A locally signed installation may have no AppGallery agreement.
  }
  return '';
}

@Component
export struct AboutMuke {
  @StorageProp('mukeLight') light: boolean = false;
  onClose: () => void = () => {};
  onForget: () => Promise<void> = async () => {};
  onClearWave: () => Promise<void> = async () => {};
  @State private active: number = 0;
  @State private paragraphs: string[] = [];
  @State private result: string = '';
  @State private statement: string = '';
  @State private linkError: boolean = false;
  private scroll: Scroller = new Scroller();

  private async openStatement(): Promise<void> {
    if (this.active !== 1 || !this.statement) { return; }
    this.linkError = false;
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      await context.startAbility({
        action: 'ohos.want.action.viewData', entities: ['entity.system.browsable'], uri: this.statement
      });
    } catch {
      if (this.active === 1) { this.linkError = true; }
    }
  }

  private async show(index: number): Promise<void> {
    this.active = index;
    this.statement = index === 1 ? hostedStatement() : '';
    this.linkError = false;
    this.result = '';
    this.paragraphs = [];
    this.scroll.scrollEdge(Edge.Top);
    if (!index) { return; }
    try {
      const name = index === 1 ? 'privacy.txt' : 'licenses.txt';
      const data = await this.getUIContext().getHostContext()!.resourceManager.getRawFileContent(name);
      if (this.active !== index) { return; }
      const content = util.TextDecoder.create('utf-8').decodeToString(data);
      const blocks: string[] = [];
      let block = '';
      for (const line of content.split('\n')) {
        block += line + '\n';
        if (block.length >= 1800) {
          blocks.push(block);
          block = '';
        }
      }
      if (block) { blocks.push(block); }
      this.paragraphs = blocks;
    } catch {
      if (this.active === index) { this.result = '无法读取随包说明，请联系 2038148424@qq.com'; }
    }
  }

  private async clearWave(): Promise<void> {
    try {
      await this.onClearWave();
      this.result = '已清除本地波形缓存，当前预览不受影响。';
    } catch { this.result = '清除失败，请稍后重试。'; }
  }

  private async forget(): Promise<void> {
    try {
      await this.onForget();
      this.result = '已清除关联记录，不影响原文件或恢复稿。';
    } catch {
      this.result = '清除失败，请稍后重试。';
    }
  }

  @Builder
  tab(title: string, index: number) {
    Button(title, { type: ButtonType.Normal }).borderRadius(7).height(34).fontSize(13)
      .backgroundColor(this.active === index ? theme(this.light).accent : theme(this.light).button).fontColor(this.active === index ? theme(this.light).base : theme(this.light).text)
      .onClick(() => { this.show(index); })
  }

  @Builder
  item(title: string, body: string) {
    Column({ space: 5 }) {
      Text(title).fontSize(14).fontWeight(FontWeight.Bold).fontColor(theme(this.light).accent)
      Text(body).fontSize(14).lineHeight(22).fontColor(theme(this.light).text).copyOption(CopyOptions.LocalDevice)
    }.width('100%').alignItems(HorizontalAlign.Start).margin({ bottom: 16 })
  }

  build() {
    Column({ space: 14 }) {
      Row({ space: 12 }) {
        Image($r('app.media.app_icon')).width(44).height(44).borderRadius(11)
        Column({ space: 3 }) {
          Text('幕刻').fontSize(21).fontWeight(FontWeight.Bold).fontColor(theme(this.light).text)
          Text('1.3.0   /   qiorz').fontColor(theme(this.light).muted).fontSize(12)
        }.alignItems(HorizontalAlign.Start)
        Blank()
        Button('关闭').fontSize(14).height(32).fontColor(theme(this.light).text).backgroundColor(theme(this.light).button).onClick(this.onClose)
      }.width('100%')
      Row({ space: 8 }) {
        this.tab('关于', 0)
        this.tab('隐私政策', 1)
        this.tab('开源许可', 2)
      }.width('100%')
      Divider().color(theme(this.light).line)
      Scroll(this.scroll) {
        Column() {
          if (this.active === 0) {
            this.item('每一句，都恰逢其时。', '面向鸿蒙平板和电脑的离线字幕编辑器。永久免费开源；基于 Aegisub 3.5.0 内核独立移植，非官方发行。')
            this.item('开始校对', '点「示例」体验逐句试听。用 I / O 在波形上定起止，Enter 确认并前进。Ctrl + S 首次另存 ASS，SRT 不保留样式。')
            this.item('工作区', '拖动两条分隔条调整视频、波形与列表。工作区可切换布局和主题、自定义快捷键。右键字幕行可直接编辑；点「对照」只读查看另一份字幕。')
            this.item('批量编辑', '打开 ASS、SSA 或 SRT。长按选中字幕，再长按另一行连续选择；支持平移、合并、改样式和删除。拆分可按光标或指定时间。质检结果点按即可定位。')
            this.item('支持与反馈', '2038148424@qq.com\nhttps://github.com/qiorz/aegisub-ohos/issues')
            this.item('内置影片', '《Big Buck Bunny》节选，来自 https://www.w3schools.com/html/mov_bbb.mp4\n(c) copyright 2008, Blender Foundation / www.bigbuckbunny.org\nCC BY 3.0 Unported · https://creativecommons.org/licenses/by/3.0/\n示例字幕为另配演示文本。影片不适用代码许可。')
          } else {
            if (this.active === 1) {
              if (this.statement) {
                Button('查看华为托管的隐私政策').height(36).fontSize(14).backgroundColor(theme(this.light).accent).fontColor(theme(this.light).base)
                  .onClick(() => { this.openStatement(); })
              }
              Text(this.linkError ? '无法打开浏览器，请阅读下方离线说明。' :
                (this.statement ? '使用浏览器打开最新政策。下方为随应用提供的离线说明。' : '未获取到托管链接，以下为随应用提供的离线说明。'))
                .fontSize(13).fontColor(theme(this.light).muted).lineHeight(20).margin({ top: 8, bottom: 12 })
            }
            ForEach(this.paragraphs, (part: string) => {
              Text(part).fontColor(theme(this.light).text).fontSize(this.active === 1 ? 14 : 12).lineHeight(this.active === 1 ? 22 : 18)
                .width('100%').copyOption(CopyOptions.LocalDevice)
            })
            if (this.active === 1) {
              Button('清除字幕与视频关联记录').fontSize(13).height(35).backgroundColor(theme(this.light).button).fontColor(theme(this.light).accent)
                .onClick(() => { this.forget(); })
              Button('清除波形缓存').fontSize(13).height(35).backgroundColor(theme(this.light).button).fontColor(theme(this.light).accent)
                .margin({ top: 8 }).onClick(() => { this.clearWave(); })
            }
          }
          if (this.result) { Text(this.result).fontSize(13).fontColor(theme(this.light).muted).margin({ top: 8 }) }
        }.alignItems(HorizontalAlign.Start).width('100%').padding({ right: 10 })
      }.align(Alignment.TopStart).layoutWeight(1).width('100%')
    }
    .width('92%').height('90%').constraintSize({ maxWidth: 660, maxHeight: 640 })
    .padding(20).backgroundColor(theme(this.light).panel).borderRadius(16)
  }
}
