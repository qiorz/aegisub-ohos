import { pointer } from '@kit.InputKit';

// Scope the cursor to the hovered splitter, including when the pane is collapsed.
export function gripCursor(ui: UIContext, inside: boolean, verticalMotion: boolean): void {
  try {
    const controller = ui.getCursorController();
    if (!inside) { controller.restoreDefault(); return; }
    controller.setCursor(verticalMotion ? pointer.PointerStyle.RESIZE_UP_DOWN : pointer.PointerStyle.RESIZE_LEFT_RIGHT);
  } catch { /* Touch-only devices need no cursor. */ }
}
