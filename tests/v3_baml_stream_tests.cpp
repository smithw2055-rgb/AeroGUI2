#define AERO_TEST_WITH_APP_HOST 1
#include "common/AeroTestHarness.hpp"
#include "aero/compiler/AeroCompilerV3.hpp"
#include "aero/visual/NativeXmlDomBridge.hpp"
#include "aero/visual/XamlBinaryStream.hpp"

#include <chrono>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

int gFailureCount = 0;

void Require(bool cond, std::string_view msg) {
    if (!cond) {
        aero::test::ReportFailure(gFailureCount, msg);
    }
}

[[nodiscard]] std::string GenerateLargeSyntheticXaml(int cardCount) {
    std::ostringstream os;
    os << "<StackPanel xmlns=\"http://schemas.microsoft.com/winfx/2006/xaml/presentation\"\n"
       << "            xmlns:x=\"http://schemas.microsoft.com/winfx/2006/xaml\"\n"
       << "            Orientation=\"Vertical\" Spacing=\"4\" Background=\"#FF0F172A\">\n"
       << "  <StackPanel.Resources>\n"
       << "    <SolidColorBrush x:Key=\"CardBg\" Color=\"#FF1E293B\"/>\n"
       << "    <SolidColorBrush x:Key=\"AccentFg\" Color=\"#FF38BDF8\"/>\n"
       << "    <DataTemplate x:Key=\"MiniItemTpl\">\n"
       << "      <Border Padding=\"6,3,6,3\" CornerRadius=\"4\" Background=\"{StaticResource CardBg}\">\n"
       << "        <TextBlock Text=\"{Binding}\" Foreground=\"#FFF8FAFC\" FontSize=\"13\"/>\n"
       << "      </Border>\n"
       << "    </DataTemplate>\n"
       << "  </StackPanel.Resources>\n"
       << "  <ItemsControl x:Name=\"TplHost\" ItemTemplate=\"{StaticResource MiniItemTpl}\">\n"
       << "    AlphaItem\n"
       << "  </ItemsControl>\n";

    for (int i = 0; i < cardCount; ++i) {
        os << "  <Border x:Name=\"Card_" << i << "\" Margin=\"8,4,8,4\" Padding=\"12,8,12,8\" "
           << "CornerRadius=\"6\" BorderThickness=\"1\" BorderBrush=\"#FF334155\" "
           << "Background=\"{StaticResource CardBg}\" HorizontalAlignment=\"Stretch\">\n"
           << "    <Grid ColumnDefinitions=\"*,Auto\" RowDefinitions=\"Auto,Auto\">\n"
           << "      <TextBlock Grid.Row=\"0\" Grid.Column=\"0\" Text=\"Metric Item #" << i << "\" "
           << "Foreground=\"#FFF8FAFC\" FontSize=\"14\" FontWeight=\"SemiBold\"/>\n"
           << "      <TextBlock Grid.Row=\"0\" Grid.Column=\"1\" Text=\"" << (i * 7 + 42) << " ms\" "
           << "Foreground=\"{StaticResource AccentFg}\" HorizontalAlignment=\"Right\"/>\n"
           << "      <ProgressBar Grid.Row=\"1\" Grid.Column=\"0\" Grid.ColumnSpan=\"2\" "
           << "Height=\"6\" Margin=\"0,6,0,0\" Minimum=\"0\" Maximum=\"100\" Value=\"" << (i % 100) << "\"/>\n"
           << "    </Grid>\n"
           << "  </Border>\n";
    }
    os << "</StackPanel>\n";
    return os.str();
}

void TestBamlWireFormatAndCompression() {
    std::cout << "[Test] BamlWireFormatAndCompression (5,000+ nodes)...\n";

    // 1,000 cards * 5 elements/card + header/resources = ~5,012 XML nodes, ~26,000 attributes!
    const std::string largeXml = GenerateLargeSyntheticXaml(1000);
    Require(largeXml.size() > 500000u, "Expected large synthetic XAML > 500 KB");

    const auto t0 = std::chrono::steady_clock::now();
    aero::AeroBamlModule baml;
    const bool ok = aero::CompileXmlToBaml(largeXml, baml);
    const auto t1 = std::chrono::steady_clock::now();
    const double compileMs = std::chrono::duration<double, std::milli>(t1 - t0).count();

    Require(ok, "CompileXmlToBaml failed on large synthetic XAML");
    Require(baml.nodes.size() > 5000u, "Expected > 5,000 BAML node instructions");
    Require(baml.attrs.size() > 20000u, "Expected > 20,000 BAML attribute instructions");

    // Verify pre-order subtreeEnd invariant on root
    Require(baml.nodes[0].subtreeEnd == baml.nodes.size(),
        "Root BamlNodeRecord::subtreeEnd must equal total node count");

    // Verify massive string deduplication: >20,000 attrs + >5,000 nodes should intern to < 3,500 unique strings!
    Require(baml.StringCount() < 3500u,
        "Expected aggressive string interning deduplication (< 3,500 unique strings)");

    // Estimate legacy Managed DOM footprint (XamlXmlNode ~280B + XamlXmlAttr 18-field ~360B)
    const std::size_t estimatedManagedDomBytes =
        baml.nodes.size() * 280u + baml.attrs.size() * 360u;
    const std::size_t compactBamlBytes = baml.CompactPayloadBytes();

    std::cout << std::fixed << std::setprecision(2)
              << "  [BENCH] Raw XML: " << (largeXml.size() / 1024.0) << " KB"
              << " | Nodes: " << baml.nodes.size()
              << " | Attrs: " << baml.attrs.size()
              << " | Unique Strings: " << baml.StringCount() << "\n"
              << "  [BENCH] Est. Legacy Managed DOM: " << (estimatedManagedDomBytes / 1024.0) << " KB"
              << " -> Compact AeroBAML Stream: " << (compactBamlBytes / 1024.0) << " KB"
              << " (" << (static_cast<double>(estimatedManagedDomBytes) / static_cast<double>(compactBamlBytes))
              << "x smaller!)\n"
              << "  [BENCH] Single-Pass Streaming Compile Time: " << compileMs << " ms\n";

    Require(compactBamlBytes * 5u < estimatedManagedDomBytes,
        "Compact BAML payload must be at least 5x smaller than legacy managed DOM");

    // Test ABML v1 binary serialization & zero-XML deserialization roundtrip
    std::vector<std::uint8_t> wireBytes;
    aero::SerializeBaml(baml, wireBytes);
    Require(wireBytes.size() == compactBamlBytes, "Serialized ABML size mismatch");
    Require(aero::HasAeroBamlMagic(wireBytes.data(), wireBytes.size()), "ABML magic check failed");

    const auto td0 = std::chrono::steady_clock::now();
    aero::AeroBamlModule roundtrip;
    const bool decOk = aero::DeserializeBaml(wireBytes.data(), wireBytes.size(), roundtrip);
    const auto td1 = std::chrono::steady_clock::now();
    const double deserMs = std::chrono::duration<double, std::milli>(td1 - td0).count();
    std::cout << "  [BENCH] Zero-Parse ABML Binary Deserialize Time: " << deserMs << " ms\n";

    Require(decOk, "DeserializeBaml failed on valid ABML wire buffer");
    Require(roundtrip.nodes.size() == baml.nodes.size(), "Roundtrip node count mismatch");
    Require(roundtrip.attrs.size() == baml.attrs.size(), "Roundtrip attr count mismatch");
    Require(roundtrip.StringCount() == baml.StringCount(), "Roundtrip string count mismatch");

    // Verify tamper detection via checksum32
    std::vector<std::uint8_t> corrupted = wireBytes;
    corrupted.back() ^= 0xFFu;
    aero::AeroBamlModule badMod;
    Require(!aero::DeserializeBaml(corrupted.data(), corrupted.size(), badMod),
        "DeserializeBaml must reject corrupted ABML payload");
}

void TestRuntimeXamlExecutionAndSubtreeSliceLifecycle() {
    std::cout << "[Test] RuntimeXamlExecutionAndSubtreeSliceLifecycle...\n";
    aero::ClearAllBamlStreamsForTesting();

    const std::string hostXaml = R"XML(
<Window xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
        xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml"
        xmlns:aero="clr-namespace:AeroGUIExtensions;assembly=Aero.GUI.Extensions"
        x:Class="BamlBench.BenchWindow"
        Width="800" Height="600">
    <Grid>
        <Border x:Name="SlotHost"/>
        <TextBlock x:Name="CompiledLoc" Text="{aero:Loc MissingCompiledKey}" Visibility="Collapsed"/>
        <TextBlock Visibility="Collapsed"><Run Text="{aero:Loc MissingCompiledInlineKey}"/></TextBlock>
    </Grid>
</Window>
)XML";

    const std::string hostRs = R"RS(
module BamlBench;
import Aero.UI;

public partial class BenchWindow : Window {
    public TextBlock LastCardTitle;
    public int ParsedChildCount = 0;
    public int ResidentBytesAfterParse = -1;
    public string BinaryLoadedText = "";

    public BenchWindow() {
        InitializeComponent();
    }

    public int RunLargeParseTest(string bigXaml) {
        UIElement root = XamlReader.Parse(bigXaml);
        if (root == null) { return -1; }
        SlotHost.Child = root;
        StackPanel sp = root as StackPanel;
        if (sp == null) { return -2; }
        ParsedChildCount = sp.ChildCount();
        ResidentBytesAfterParse = XamlReader.ActiveBinaryStreamBytes();
        Border lastCard = root.FindName("Card_299") as Border;
        if (lastCard == null) { return -3; }
        Grid g = lastCard.Child as Grid;
        if (g == null || g.ChildCount() < 2) { return -4; }
        LastCardTitle = g.ChildAt(0) as TextBlock;
        // Dynamically add another item to ItemsControl to prove the sliced DataTemplate micro-stream
        // works AFTER the transient 300-card parent BAML stream was released!
        ItemsControl ic = root.FindName("TplHost") as ItemsControl;
        if (ic == null) { return -5; }
        ic.AddItem("BetaAfterRelease");
        return ParsedChildCount;
    }

    public string RunLocalizationFallback(string xml) {
        if (CompiledLoc.Text != "MissingCompiledKey" ||
            CompiledLoc.GetResourceReferenceKey("Text") != "MissingCompiledKey") {
            return "compiled initial=" + CompiledLoc.Text;
        }
        var compiledLocResources = new ResourceDictionary();
        compiledLocResources.Set("MissingCompiledKey", "Compiled Translation");
        this.Resources = compiledLocResources;
        if (CompiledLoc.Text != "Compiled Translation") { return "compiled late=" + CompiledLoc.Text; }
        this.Resources = new ResourceDictionary();
        if (CompiledLoc.Text != "MissingCompiledKey") { return "compiled removed=" + CompiledLoc.Text; }

        UIElement root = XamlReader.Parse(xml);
        if (root == null) { return "runtime parse failed"; }
        SlotHost.Child = root;
        Button btn = root.FindName("Btn") as Button;
        TextBlock dyn = root.FindName("PlainDynamic") as TextBlock;
        TextBlock stat = root.FindName("PlainStatic") as TextBlock;
        if (btn == null || dyn == null || stat == null) { return "runtime names unresolved"; }
        string before = DependencyObject.UnboxString(btn.GetPropertyValue("Content"), "");
        if (before != "MissingLocKey" || btn.GetResourceReferenceKey("Content") != "MissingLocKey" ||
            dyn.Text != "" || stat.Text != "") { return "runtime initial=" + before; }
        var runtimeLocResources = new ResourceDictionary();
        runtimeLocResources.Set("MissingLocKey", "Localized Translation");
        root.Resources = runtimeLocResources;
        string resolved = DependencyObject.UnboxString(btn.GetPropertyValue("Content"), "");
        if (resolved != "Localized Translation" || dyn.Text != resolved || stat.Text != "") {
            return "runtime late=" + resolved + "; dyn=" + dyn.Text + "; static=" + stat.Text;
        }
        root.Resources = new ResourceDictionary();
        string after = DependencyObject.UnboxString(btn.GetPropertyValue("Content"), "");
        if (after != "MissingLocKey" || stat.Text != "") { return "runtime removed=" + after; }
        return before + "|" + resolved + "|" + after + "|Compiled Translation";
    }

    public string RunDirectAbmlBinaryLoad(string abmlBlob) {
        UIElement root = XamlReader.Parse(abmlBlob);
        if (root == null) { return "NULL"; }
        TextBlock tb = root.FindName("BinTb") as TextBlock;
        return tb != null ? tb.Text : "NO_TB";
    }
}
)RS";

    aero::AeroV3CompileInput in;
    in.stdlibRootDir = AERO_STDLIB_DIR;
    in.includeStdlib = true;
    in.treeShakeStdlib = true;
    in.optimizeBytecode = true;
    in.xamlPath = "BenchWindow.xaml";
    in.xamlContent = hostXaml;
    in.scriptSources.push_back(aero::SourceFile{"BenchWindow.rs", hostRs});

    aero::AeroAppHostConfig cfg;
    cfg.viewportWidth = 800u;
    cfg.viewportHeight = 600u;
    cfg.headless = true;
    cfg.preferSoftwareRasterizer = true;

    aero::AeroAppHost host(cfg);
    std::string initErr;
    const bool compiledAndLoaded = host.CompileAndLoad(in, &initErr);
    Require(compiledAndLoaded, "AeroAppHost CompileAndLoad failed: " + initErr);
    if (!host.RootVisualNode().IsValid()) {
        return;
    }
    host.StepFrame(0.016f, true);

    // 300 cards (~1,512 nodes, ~200 KB XML) with 1 embedded DataTemplate
    const std::string mediumLargeXml = GenerateLargeSyntheticXaml(300);
    aero::AeroBamlModule fullMeasureMod;
    Require(aero::CompileXmlToBaml(mediumLargeXml, fullMeasureMod), "Full BAML measure compile failed");
    const std::size_t fullTransientBytes = fullMeasureMod.CompactPayloadBytes();

    const aero::ObjectRef rootObj = host.RootScriptObject();
    Require(rootObj.valid(), "RootScriptObject invalid");

    const auto t0 = std::chrono::steady_clock::now();
    const std::vector<aero::UnifiedValue> argsXml{aero::UnifiedValue{aero::rs_rt::StringValue{mediumLargeXml}}};
    aero::UnifiedValue retVal{};
    const bool invoked = host.InvokeScriptMethod(
        rootObj, "RunLargeParseTest", argsXml, &retVal, aero::DomainKind::UiPresentation);
    const auto t1 = std::chrono::steady_clock::now();
    const double parseAndInstantiateMs = std::chrono::duration<double, std::milli>(t1 - t0).count();

    Require(invoked, "Invoke RunLargeParseTest failed");
    std::int64_t childCnt = 0;
    (void)retVal.tryGetInt64(childCnt);
    Require(childCnt == 301, "Expected 301 StackPanel children (1 ItemsControl + 300 Cards), got " + std::to_string(childCnt));

    // Verify transient BAML stream was immediately freed and ONLY the tiny DataTemplate slice remains!
    const std::size_t retainedBytes = aero::GetTotalResidentBamlStreamBytes();
    const std::size_t liveStreams = aero::GetLiveBamlStreamCount();
    std::cout << "  [BENCH] 1,512-node XamlReader.Parse + UI Instantiation: " << parseAndInstantiateMs << " ms\n"
              << "  [BENCH] Transient BAML Stream Size: " << fullTransientBytes << " B"
              << " -> Retained After Parse (Template Slice Only): " << retainedBytes
              << " B across " << liveStreams << " micro-stream(s)\n";

    Require(liveStreams == 1u,
        "Expected exactly 1 retained template slice micro-stream after Parse(), got " + std::to_string(liveStreams));
    Require(retainedBytes > 0u && retainedBytes < 2048u,
        "Retained DataTemplate micro-stream should be < 2 KB, got " + std::to_string(retainedBytes));

    // Also test direct zero-XML-parse execution from pre-serialized ABML v1 binary bytes!
    const std::string miniXml =
        "<Border xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation' "
        "xmlns:x='http://schemas.microsoft.com/winfx/2006/xaml' Padding='10' Background='#FF112233'>"
        "<TextBlock x:Name='BinTb' Text='LoadedFromBinaryABML!' Foreground='#FFFFFFFF'/></Border>";
    aero::AeroBamlModule miniBaml;
    Require(aero::CompileXmlToBaml(miniXml, miniBaml), "Compile miniXml failed");
    std::vector<std::uint8_t> abmlWire;
    aero::SerializeBaml(miniBaml, abmlWire);
    const std::string abmlBlobStr(reinterpret_cast<const char*>(abmlWire.data()), abmlWire.size());

    const std::vector<aero::UnifiedValue> argsBin{aero::UnifiedValue{aero::rs_rt::StringValue{abmlBlobStr}}};
    aero::UnifiedValue binRet{};
    Require(host.InvokeScriptMethod(
                rootObj, "RunDirectAbmlBinaryLoad", argsBin, &binRet, aero::DomainKind::UiPresentation),
        "Invoke RunDirectAbmlBinaryLoad failed");
    std::string binOut;
    if (const auto* sv = std::get_if<aero::rs_rt::StringValue>(&binRet)) {
        binOut = sv->str();
    } else if (const auto* ref = std::get_if<aero::rs_rt::ObjectRef>(&binRet);
               ref && ref->valid() && ref->kind == aero::rs_rt::ObjectKind::String) {
        if (const auto opt = host.Domains().stringViewAcrossDomains(*ref)) {
            binOut.assign(opt->data(), opt->size());
        }
    }
    Require(binOut == "LoadedFromBinaryABML!",
        "Direct ABML binary execution failed, got='" + binOut + "'");
    Require(aero::GetLiveBamlStreamCount() == 1u,
        "Direct ABML transient stream must also be freed immediately after Parse()");

    const std::string locXml = R"XML(
<StackPanel xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
            xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml"
            xmlns:l="clr-namespace:AeroGUIExtensions;assembly=Aero.GUI.Extensions">
    <Button x:Name="Btn" Content="{l:Loc ResourceKey = 'MissingLocKey'}"/>
    <TextBlock x:Name="PlainDynamic" Text="{DynamicResource MissingLocKey}"/>
    <TextBlock x:Name="PlainStatic" Text="{StaticResource MissingLocKey}"/>
</StackPanel>
)XML";
    aero::UnifiedValue locRet{};
    Require(host.InvokeScriptMethod(rootObj, "RunLocalizationFallback",
                {aero::UnifiedValue{aero::rs_rt::StringValue{locXml}}}, &locRet, aero::DomainKind::UiPresentation),
        "Invoke RunLocalizationFallback failed");
    std::string locText;
    if (const auto* sv = std::get_if<aero::rs_rt::StringValue>(&locRet)) {
        locText = sv->str();
    } else if (const auto* ref = std::get_if<aero::rs_rt::ObjectRef>(&locRet);
               ref && ref->valid() && ref->kind == aero::rs_rt::ObjectKind::String) {
        if (const auto text = host.Domains().stringViewAcrossDomains(*ref)) {
            locText.assign(text->data(), text->size());
        }
    }
    std::cout << "  [LOC] Resolved text: " << locText << '\n';
    Require(locText == "MissingLocKey|Localized Translation|MissingLocKey|Compiled Translation",
        "Runtime and generated Loc fallback/refresh misbehaved, got='" + locText + "'");
}

} // namespace

int main() {
    TestBamlWireFormatAndCompression();
    TestRuntimeXamlExecutionAndSubtreeSliceLifecycle();

    if (gFailureCount != 0) {
        std::cerr << "[FAIL] v3_baml_stream_tests failed with " << gFailureCount << " error(s).\n";
        return 1;
    }
    std::cout << "[PASS] All v3_baml_stream_tests passed!\n";
    return 0;
}
