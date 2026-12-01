module Aero.UI.Toolkit;
import Aero.UI;
import Aero.Native;
import RealScript.Math;

public static class ToolkitXamlRuntimeInit {
    private static bool _installed = false;

    public static void __AeroPackageInit() {
        if (_installed) { return; }
        _installed = true;

        DragDrop.EnsureInstalled();
        RichText.Register();

        XamlRuntimeExtensionRegistry.RegisterBoolAttachedProp("DragDrop.MatchKind");
        XamlRuntimeExtensionRegistry.RegisterBoolAttachedProp("DragDrop.IsOverlayHost");
        XamlRuntimeExtensionRegistry.RegisterBoolAttachedProp("DragDrop.AutoTransfer");
        XamlRuntimeExtensionRegistry.RegisterBoolAttachedProp("DragDrop.IsContentEmpty");
        XamlRuntimeExtensionRegistry.RegisterBoolAttachedProp("DragDrop.IsDropCompatible");

        XamlRuntimeExtensionRegistry.RegisterAttachedAttrHandler((UIElement el, string propName, DependencyObject valBox) => {
            if (el == null || propName == null) { return false; }
            if (propName == "TransitionContentPresenter.Enter" || propName.EndsWith(":TransitionContentPresenter.Enter")) {
                if (valBox is Storyboard) {
                    TransitionContentPresenter.SetEnterStoryboard(el, valBox as Storyboard);
                } else {
                    TransitionContentPresenter.SetEnterKey(el, DependencyObject.UnboxString(valBox, "").Trim());
                }
                return true;
            }
            if (propName == "TransitionContentPresenter.Exit" || propName.EndsWith(":TransitionContentPresenter.Exit")) {
                if (valBox is Storyboard) {
                    TransitionContentPresenter.SetExitStoryboard(el, valBox as Storyboard);
                } else {
                    TransitionContentPresenter.SetExitKey(el, DependencyObject.UnboxString(valBox, "").Trim());
                }
                return true;
            }
            if (propName == "RichText.Text" || propName.EndsWith(":RichText.Text")) {
                RichText.Register();
                if (el is TextBlock) {
                    RichText.Apply(el as TextBlock, DependencyObject.UnboxString(valBox, ""));
                }
                return true;
            }
            if (propName == "RiveControl.Source" || propName.EndsWith(":RiveControl.Source")) {
                RiveControl.SetSource(el, DependencyObject.UnboxString(valBox, ""));
                return true;
            }
            return false;
        });

        XamlRuntimeExtensionRegistry.RegisterChildAttachHandler((UIElement parent, DependencyObject childObj) => {
            if (parent is RiveControl && childObj is RiveInput) {
                (parent as RiveControl).AddInput(childObj as RiveInput);
                return true;
            }
            return false;
        });

        XamlRuntimeExtensionRegistry.RegisterElementPropHandler(
            (IXamlStreamCallbacks cb, int sid, int propPc, int endPc, string rawProp, string shortProp, UIElement el) => {
                if (shortProp == "Triggers" && rawProp.Contains("Interaction.")) {
                    int ch = propPc + 1;
                    while (ch < endPc) {
                        BehaviorTriggerBase trig = ToolkitXamlRuntimeInit.BuildBehaviorTriggerNode(cb, sid, ch, el);
                        if (trig != null) { Interaction.AddTrigger(el, trig); }
                        ch = cb.SubtreeEnd(sid, ch);
                    }
                    return true;
                }
                if (shortProp == "Behaviors" && rawProp.Contains("Interaction.")) {
                    int ch = propPc + 1;
                    while (ch < endPc) {
                        BehaviorBase beh = ToolkitXamlRuntimeInit.BuildBehaviorNode(cb, sid, ch, el);
                        if (beh != null) { Interaction.AddBehavior(el, beh); }
                        ch = cb.SubtreeEnd(sid, ch);
                    }
                    return true;
                }
                if (shortProp == "Destinations" && rawProp.Contains("Navigation.") && el is ContentControl) {
                    int ch = propPc + 1;
                    while (ch < endPc) {
                        DependencyObject dObj = cb.BuildObject(sid, ch, el);
                        if (dObj is NavDestination) {
                            Navigation.RegisterDestination(el, dObj as NavDestination);
                        }
                        ch = cb.SubtreeEnd(sid, ch);
                    }
                    return true;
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

        XamlRuntimeExtensionRegistry.RegisterStylePropHandler(
            (IXamlStreamCallbacks cb, int sid, int propPc, int endPc, string localTag, Style st) => {
                if (localTag == "StyleInteraction.Triggers" || localTag.EndsWith(":StyleInteraction.Triggers")) {
                    int k = propPc + 1;
                    while (k < endPc) {
                        BehaviorTriggerBase btr = ToolkitXamlRuntimeInit.BuildBehaviorTriggerNode(cb, sid, k, null);
                        if (btr != null) { st.AddBehaviorTrigger(btr); }
                        k = cb.SubtreeEnd(sid, k);
                    }
                    return true;
                }
                return false;
            });
    }

    public static BehaviorTriggerBase BuildBehaviorTriggerNode(
        IXamlStreamCallbacks cb, int sid, int pc, UIElement host) {
        string tag = cb.NodeLocalName(sid, pc);
        if (tag == "StyleTriggerCollection") {
            int sub = pc + 1;
            int subEnd = cb.SubtreeEnd(sid, pc);
            if (sub < subEnd) {
                return BuildBehaviorTriggerNode(cb, sid, sub, host);
            }
            return null;
        }
        BehaviorTriggerBase trig = null;

        if (tag == "EventTrigger") {
            var bet = new BehaviorEventTrigger(cb.NodeAttr(sid, pc, "EventName"));
            string sn = cb.NodeAttr(sid, pc, "SourceName");
            if (sn != null) { bet.SourceName = sn; }
            string so = cb.NodeAttr(sid, pc, "SourceObject");
            if (so != null && cb.LooksLikeMarkup(so)) {
                string kind = cb.ExtractMarkupKind(so);
                if (kind == "Binding") {
                    Binding pb = cb.ParseBindingAttr(so);
                    if (pb != null && pb.ElementName.Length > 0) { bet.SourceName = pb.ElementName; }
                }
            }
            trig = bet;
        } else if (tag == "DataTrigger") {
            var bdt = new BehaviorDataTrigger();
            string bindAttr = cb.NodeAttr(sid, pc, "Binding");
            if (bindAttr != null && cb.LooksLikeMarkup(bindAttr)) {
                Binding pb = cb.ParseBindingAttr(bindAttr);
                if (pb != null) {
                    bdt.BindingPath = pb.Path;
                    bdt.ElementName = pb.ElementName;
                    bdt.RelativeSourceMode = pb.RelativeSourceMode;
                    bdt.RelativeSourceAncestorType = pb.RelativeSourceAncestorType;
                }
            }
            string cmp = cb.NodeAttr(sid, pc, "Comparison");
            if (cmp != null) { bdt.Comparison = cmp; }
            string v = cb.NodeAttr(sid, pc, "Value");
            if (v != null) {
                if (cb.LooksLikeMarkup(v)) {
                    string vKind = cb.ExtractMarkupKind(v);
                    if (vKind == "Binding" || vKind == "TemplateBinding") {
                        bdt.ValueBinding = cb.ParseBindingAttr(v);
                    } else {
                        bdt.SetValueBox(cb.ResolveMarkup(v, host));
                    }
                } else {
                    bdt.SetValueBox(DependencyObject.BoxString(v));
                }
            }
            trig = bdt;
        } else if (tag == "PropertyChangedTrigger") {
            var pct = new PropertyChangedTrigger();
            string bindAttr = cb.NodeAttr(sid, pc, "Binding");
            if (bindAttr != null && cb.LooksLikeMarkup(bindAttr)) {
                pct.Binding = cb.ParseBindingAttr(bindAttr);
            }
            trig = pct;
        } else if (tag == "KeyTrigger") {
            var kt = new KeyTrigger();
            string keyAttr = cb.NodeAttr(sid, pc, "Key");
            if (keyAttr != null) { kt.Key = EnumConvert.ParseKeyCode(keyAttr); }
            string modAttr = cb.NodeAttr(sid, pc, "Modifiers");
            if (modAttr != null) { kt.Modifiers = KeyModifiers.Parse(modAttr); }
            trig = kt;
        } else if (tag == "StoryboardCompletedTrigger") {
            var sct = new StoryboardCompletedTrigger();
            string sbAttr = cb.NodeAttr(sid, pc, "Storyboard");
            if (sbAttr != null && cb.LooksLikeMarkup(sbAttr)) {
                DependencyObject sbBox = cb.ResolveMarkup(sbAttr, host);
                if (sbBox is Storyboard) { sct.Storyboard = sbBox as Storyboard; }
            }
            trig = sct;
        }

        if (trig == null) { return null; }
        int actPc = pc + 1;
        int endPc = cb.SubtreeEnd(sid, pc);
        while (actPc < endPc) {
            int actEnd = cb.SubtreeEnd(sid, actPc);
            string actLocal = cb.NodeLocalName(sid, actPc);
            if (actLocal == "DataTrigger.Value" && trig is BehaviorDataTrigger) {
                if (cb.ChildCount(sid, actPc) > 0) {
                    int valChild = actPc + 1;
                    if (cb.NodeLocalName(sid, valChild) == "Binding") {
                        (trig as BehaviorDataTrigger).ValueBinding = cb.ParseBindingElement(sid, valChild);
                    } else {
                        (trig as BehaviorDataTrigger).SetValueBox(cb.BuildObject(sid, valChild, host));
                    }
                } else {
                    string dvTxt = cb.NodeText(sid, actPc).Trim();
                    if (dvTxt.Length > 0) {
                        (trig as BehaviorDataTrigger).SetValueBox(DependencyObject.BoxString(dvTxt));
                    }
                }
                actPc = actEnd;
                continue;
            }
            if (actLocal == "Interaction.Behaviors" || actLocal.EndsWith(".Behaviors")) {
                int b = actPc + 1;
                while (b < actEnd) {
                    if (cb.NodeLocalName(sid, b) == "ConditionBehavior") {
                        AddConditionsFromBehaviorNode(cb, sid, b, trig, host);
                    }
                    b = cb.SubtreeEnd(sid, b);
                }
                actPc = actEnd;
                continue;
            }
            TriggerAction act = BuildTriggerActionNode(cb, sid, actPc, host);
            if (act != null) { trig.AddAction(act); }
            actPc = actEnd;
        }
        return trig;
    }

    private static void AddConditionsFromBehaviorNode(
        IXamlStreamCallbacks cb, int sid, int pc, BehaviorTriggerBase trig, UIElement host) {
        if (trig == null) { return; }
        int ch = pc + 1;
        int endPc = cb.SubtreeEnd(sid, pc);
        while (ch < endPc) {
            string chLocal = cb.NodeLocalName(sid, ch);
            if (chLocal == "ConditionalExpression" || chLocal.EndsWith(".Condition")) {
                int exprPc = chLocal == "ConditionalExpression"
                    ? ch
                    : (cb.ChildCount(sid, ch) > 0 ? (ch + 1) : -1);
                if (exprPc >= 0) {
                    int ccPc = exprPc + 1;
                    int exprEnd = cb.SubtreeEnd(sid, exprPc);
                    while (ccPc < exprEnd) {
                        if (cb.NodeLocalName(sid, ccPc) == "ComparisonCondition") {
                            string leftAttr = cb.NodeAttr(sid, ccPc, "LeftOperand");
                            string opAttr = cb.NodeAttr(sid, ccPc, "Operator");
                            string rightAttr = cb.NodeAttr(sid, ccPc, "RightOperand");
                            string path = leftAttr == null ? "" : leftAttr;
                            string elemName = "";
                            if (leftAttr != null && cb.LooksLikeMarkup(leftAttr)) {
                                Binding spec = cb.ParseBindingAttr(leftAttr);
                                if (spec != null) {
                                    path = spec.Path;
                                    elemName = spec.ElementName;
                                }
                            }
                            DependencyObject rBox = rightAttr != null
                                ? (cb.LooksLikeMarkup(rightAttr) ? cb.ResolveMarkup(rightAttr, host) : DependencyObject.BoxString(rightAttr))
                                : null;
                            trig.AddCondition(new ComparisonCondition(path, opAttr == null ? "Equal" : opAttr, rBox, elemName));
                        }
                        ccPc = cb.SubtreeEnd(sid, ccPc);
                    }
                }
            }
            ch = cb.SubtreeEnd(sid, ch);
        }
    }

    private static void ApplyActionTargetAttrs(
        IXamlStreamCallbacks cb, TriggerAction act, int sid, int pc) {
        if (act == null) { return; }
        string tn = cb.NodeAttr(sid, pc, "TargetName");
        if (tn != null) { act.TargetName = tn; }
        string toAttr = cb.NodeAttr(sid, pc, "TargetObject");
        if (toAttr != null && cb.LooksLikeMarkup(toAttr)) {
            string kind = cb.ExtractMarkupKind(toAttr);
            if (kind == "Binding" || kind == "TemplateBinding") {
                Binding pb = cb.ParseBindingAttr(toAttr);
                if (pb != null) {
                    string effPath = pb.Path.Length > 0 ? pb.Path : ".";
                    act.SetTargetObjectBinding(effPath, pb.RelativeSourceMode, pb.RelativeSourceAncestorType, pb.ElementName);
                }
            }
        }
    }

    private static TriggerAction BuildTriggerActionNode(
        IXamlStreamCallbacks cb, int sid, int pc, UIElement host) {
        string tag = cb.NodeLocalName(sid, pc);
        if (tag == "ChangePropertyAction") {
            var act = new ChangePropertyAction();
            string pn = cb.NodeAttr(sid, pc, "PropertyName");
            if (pn != null) { act.PropertyName = cb.StripOuterParens(pn); }
            ApplyActionTargetAttrs(cb, act, sid, pc);
            string an = cb.NodeNameAttr(sid, pc);
            if (an.Length > 0) { act.ActionName = an; }
            string valAttr = cb.NodeAttr(sid, pc, "Value");
            if (valAttr != null) {
                if (cb.LooksLikeMarkup(valAttr)) {
                    string kind = cb.ExtractMarkupKind(valAttr);
                    if (kind == "Binding" || kind == "TemplateBinding") {
                        act.ValueBinding = cb.ParseBindingAttr(valAttr);
                    } else {
                        act.SetValueBox(cb.ResolveMarkup(valAttr, host));
                    }
                } else {
                    act.SetValueBox(DependencyObject.BoxString(valAttr));
                }
            }
            return act;
        }
        if (tag == "ControlStoryboardAction") {
            var csa = new ControlStoryboardAction();
            string sbAttr = cb.NodeAttr(sid, pc, "Storyboard");
            if (sbAttr != null && cb.LooksLikeMarkup(sbAttr)) {
                DependencyObject sbBox = cb.ResolveMarkup(sbAttr, host);
                if (sbBox is Storyboard) { csa.Storyboard = sbBox as Storyboard; }
            }
            string opt = cb.NodeAttr(sid, pc, "ControlStoryboardOption");
            if (opt != null) { csa.ControlStoryboardOption = opt; }
            return csa;
        }
        if (tag == "InvokeCommandAction") {
            var ica = new InvokeCommandAction();
            ApplyActionTargetAttrs(cb, ica, sid, pc);
            string cmdAttr = cb.NodeAttr(sid, pc, "Command");
            if (cmdAttr != null && cb.LooksLikeMarkup(cmdAttr)) {
                Binding cpb = cb.ParseBindingAttr(cmdAttr);
                if (cpb != null) { ica.CommandPath = cpb.Path; }
            }
            string cpAttr = cb.NodeAttr(sid, pc, "CommandParameter");
            if (cpAttr != null) {
                if (cb.LooksLikeMarkup(cpAttr)) {
                    string cpKind = cb.ExtractMarkupKind(cpAttr);
                    if (cpKind == "Binding" || cpKind == "TemplateBinding") {
                        Binding ppb = cb.ParseBindingAttr(cpAttr);
                        if (ppb != null) {
                            ica.CommandParameterPath = ppb.Path.Length > 0 ? ppb.Path : ".";
                            ica.CommandParameterElementName = ppb.ElementName;
                            ica.CommandParameterRelativeMode = ppb.RelativeSourceMode;
                            ica.CommandParameterAncestorType = ppb.RelativeSourceAncestorType;
                        }
                    } else {
                        ica.SetCommandParameterBox(cb.ResolveMarkup(cpAttr, host));
                    }
                } else {
                    ica.SetCommandParameter(cpAttr);
                }
            }
            string pea = cb.NodeAttr(sid, pc, "PassEventArgsToCommand");
            if (pea != null) { ica.PassEventArgsToCommand = ParseUtil.ParseBool(pea, false); }
            return ica;
        }
        if (tag == "PlaySoundAction") {
            var psa = new PlaySoundAction();
            string srcAttr = cb.NodeAttr(sid, pc, "Source");
            if (srcAttr != null) { psa.Source = srcAttr; }
            string volAttr = cb.NodeAttr(sid, pc, "Volume");
            if (volAttr != null) { psa.Volume = ParseUtil.ParseFloat(volAttr, 1.0f); }
            return psa;
        }
        if (tag == "NavigateToAction") {
            var nta = new NavigateToAction();
            string did = cb.NodeAttr(sid, pc, "DestinationId");
            if (did != null) { nta.DestinationId = did; }
            ApplyActionTargetAttrs(cb, nta, sid, pc);
            return nta;
        }
        if (tag == "NavigateBackAction") {
            var nba = new NavigateBackAction();
            ApplyActionTargetAttrs(cb, nba, sid, pc);
            return nba;
        }
        if (tag == "RemoveElementAction") {
            var rea = new RemoveElementAction();
            ApplyActionTargetAttrs(cb, rea, sid, pc);
            return rea;
        }
        if (tag == "GoToStateAction") {
            var gts = new GoToStateAction();
            string sn = cb.NodeAttr(sid, pc, "StateName");
            if (sn != null) { gts.StateName = sn; }
            ApplyActionTargetAttrs(cb, gts, sid, pc);
            string ut = cb.NodeAttr(sid, pc, "UseTransitions");
            if (ut != null) { gts.UseTransitions = ParseUtil.ParseBool(ut, true); }
            return gts;
        }
        if (tag == "SetFocusAction") {
            var sfa = new SetFocusAction();
            ApplyActionTargetAttrs(cb, sfa, sid, pc);
            return sfa;
        }
        return null;
    }

    public static BehaviorBase BuildBehaviorNode(
        IXamlStreamCallbacks cb, int sid, int pc, UIElement host) {
        string tag = cb.NodeLocalName(sid, pc);
        if (tag == "MouseDragElementBehavior") {
            var mdb = new MouseDragElementBehavior();
            string c = cb.NodeAttr(sid, pc, "ConstrainToParentBounds");
            if (c != null) { mdb.ConstrainToParentBounds = ParseUtil.ParseBool(c, false); }
            return mdb;
        }
        if (tag == "TranslateZoomRotateBehavior") {
            var tzb = new TranslateZoomRotateBehavior();
            string sg = cb.NodeAttr(sid, pc, "SupportedGestures");
            if (sg != null) { tzb.SupportedGestures = sg; }
            return tzb;
        }
        if (tag == "BackgroundEffectBehavior") {
            var beb = new BackgroundEffectBehavior();
            if (cb.ChildCount(sid, pc) > 0) {
                DependencyObject effBox = cb.BuildObject(sid, pc + 1, host);
                if (effBox is Effect) { beb.Effect = effBox as Effect; }
            }
            return beb;
        }
        return null;
    }
}
