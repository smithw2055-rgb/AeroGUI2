module Aero.UI.Media;
import Aero.UI;
import Aero.Native;

public static class MediaXamlRuntimeInit {
    private static bool _installed = false;

    public static void __AeroPackageInit() {
        if (_installed) { return; }
        _installed = true;

        XamlElementFactoryRegistry.Register("MediaElement", () => { return new MediaElement(); });
    }
}
