module Aero.UI.Motion;
import Aero.UI;
import Aero.Native;
import Aero.UI.Motion.Native;

public static class MotionXamlRuntimeInit {
    private static bool _installed = false;

    public static void __AeroPackageInit() {
        if (_installed) { return; }
        _installed = true;

        XamlElementFactoryRegistry.Register("MotionView", () => { return new MotionView(); });
        XamlElementFactoryRegistry.Register("MotionStage", () => { return new MotionStage(); });
        XamlElementFactoryRegistry.Register("MotionInput", () => { return new MotionInput(); });
        XamlElementFactoryRegistry.Register("MotionSlot", () => { return new MotionSlot(); });
        XamlElementFactoryRegistry.Register("RiveControl", () => { return new RiveControl(); });
        XamlElementFactoryRegistry.Register("RiveInput", () => { return new RiveInput(); });

        XamlRuntimeExtensionRegistry.RegisterAttachedAttrHandler((UIElement el, string propName, DependencyObject valBox) => {
            if (el == null || propName == null) { return false; }
            if (propName == "RiveControl.Source" || propName.EndsWith(":RiveControl.Source")) {
                RiveControl.SetSource(el, DependencyObject.UnboxString(valBox, ""));
                return true;
            }
            return false;
        });

        XamlRuntimeExtensionRegistry.RegisterChildAttachHandler((UIElement parent, DependencyObject childObj) => {
            if (parent is MotionView) {
                MotionView mv = parent as MotionView;
                if (childObj is MotionInput) {
                    mv.AddInput(childObj as MotionInput);
                    return true;
                }
                if (childObj is MotionSlot) {
                    mv.AddSlot(childObj as MotionSlot);
                    return true;
                }
            }
            if (parent is RiveControl && childObj is RiveInput) {
                (parent as RiveControl).AddInput(childObj as RiveInput);
                return true;
            }
            return false;
        });

        XamlRuntimeExtensionRegistry.RegisterElementPropHandler(
            (IXamlStreamCallbacks cb, int sid, int propPc, int endPc, string rawProp, string shortProp, UIElement el) => {
                if (el is MotionView) {
                    MotionView mv = el as MotionView;
                    if (shortProp == "Inputs") {
                        int ch = propPc + 1;
                        while (ch < endPc) {
                            DependencyObject obj = cb.BuildObject(sid, ch, el);
                            if (obj is MotionInput) {
                                mv.AddInput(obj as MotionInput);
                            }
                            ch = cb.SubtreeEnd(sid, ch);
                        }
                        return true;
                    }
                    if (shortProp == "Slots") {
                        int ch = propPc + 1;
                        while (ch < endPc) {
                            DependencyObject obj = cb.BuildObject(sid, ch, el);
                            if (obj is MotionSlot) {
                                mv.AddSlot(obj as MotionSlot);
                            }
                            ch = cb.SubtreeEnd(sid, ch);
                        }
                        return true;
                    }
                }
                if (shortProp == "Inputs" && el is RiveControl) {
                    int ch = propPc + 1;
                    while (ch < endPc) {
                        DependencyObject rCh = cb.BuildObject(sid, ch, el);
                        if (rCh is RiveInput) { (el as RiveControl).AddInput(rCh as RiveInput); }
                        ch = cb.SubtreeEnd(sid, ch);
                    }
                    return true;
                }
                return false;
            });
    }
}
