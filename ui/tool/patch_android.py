import os
import json
import re
import sys
from pathlib import Path

root = Path(sys.argv[1])
icon = Path(sys.argv[2])
here = Path(__file__).resolve().parent
repo = here.parent.parent
main_dir = root / "android" / "app" / "src" / "main"

manifest = main_dir / "AndroidManifest.xml"
text = manifest.read_text(encoding="utf-8")
if "xmlns:tools" not in text:
    text = text.replace("<manifest ", '<manifest xmlns:tools="http://schemas.android.com/tools" ', 1)
perms = [
    '<uses-permission android:name="android.permission.PACKAGE_USAGE_STATS" tools:ignore="ProtectedPermissions"/>',
    '<uses-permission android:name="android.permission.QUERY_ALL_PACKAGES"/>',
    '<uses-permission android:name="android.permission.INTERNET"/>',
    '<uses-permission android:name="android.permission.REQUEST_IGNORE_BATTERY_OPTIMIZATIONS"/>',
    '<uses-permission android:name="android.permission.POST_NOTIFICATIONS"/>',
    '<uses-permission android:name="android.permission.VIBRATE"/>',
    '<uses-permission android:name="android.permission.FOREGROUND_SERVICE"/>',
    '<uses-permission android:name="android.permission.FOREGROUND_SERVICE_SPECIAL_USE"/>',
    '<uses-permission android:name="android.permission.RECEIVE_BOOT_COMPLETED"/>',
    '<uses-permission android:name="android.permission.REQUEST_INSTALL_PACKAGES"/>',
    '<uses-permission android:name="android.permission.ACCESS_WIFI_STATE"/>',
    '<uses-permission android:name="android.permission.ACCESS_NETWORK_STATE"/>',
]
STORE = os.environ.get("STORE_BUILD", "").lower() == "true"
if STORE:
    perms = [p for p in perms if "REQUEST_INSTALL_PACKAGES" not in p]
    text = re.sub(r'\s*<uses-permission android:name="android.permission.REQUEST_INSTALL_PACKAGES"\s*/>', "", text)
for p in perms:
    name = re.search(r'android:name="([^"]+)"', p).group(1)
    if name not in text:
        text = re.sub(r"(<manifest[^>]*>)", lambda m: m.group(1) + "\n    " + p, text, count=1)
text = re.sub(r'android:label="[^"]*"', 'android:label="Wolium"', text, count=1)
if "allowBackup" not in text:
    text = text.replace("<application", '<application android:allowBackup="true"', 1)
if "FileProvider" not in text:
    provider = (
        '        <provider android:name="androidx.core.content.FileProvider" android:authorities="${applicationId}.fileprovider" '
        'android:exported="false" android:grantUriPermissions="true">\n'
        '            <meta-data android:name="android.support.FILE_PROVIDER_PATHS" android:resource="@xml/file_paths"/>\n'
        "        </provider>\n"
    )
    text = text.replace("</application>", provider + "    </application>", 1)
if "ApiService" not in text:
    api = (
        '        <service android:name=".ApiService" android:exported="false" android:foregroundServiceType="specialUse">\n'
        '            <property android:name="android.app.PROPERTY_SPECIAL_USE_FGS_SUBTYPE" android:value="local_loopback_api"/>\n'
        "        </service>\n"
        '        <service android:name=".BrowserService" android:exported="false" android:label="@string/wolium_a11y_label" android:permission="android.permission.BIND_ACCESSIBILITY_SERVICE">\n'
        '            <intent-filter><action android:name="android.accessibilityservice.AccessibilityService"/></intent-filter>\n'
        '            <meta-data android:name="android.accessibilityservice" android:resource="@xml/browser_service"/>\n'
        "        </service>\n"
        '        <receiver android:name=".BootReceiver" android:exported="true">\n'
        '            <intent-filter><action android:name="android.intent.action.BOOT_COMPLETED"/></intent-filter>\n'
        "        </receiver>\n"
    )
    text = text.replace("</application>", api + "    </application>", 1)
manifest.write_text(text, encoding="utf-8")

xml_dir = main_dir / "res" / "xml"
xml_dir.mkdir(parents=True, exist_ok=True)
(xml_dir / "file_paths.xml").write_text(
    '<?xml version="1.0" encoding="utf-8"?>\n<paths>\n    <cache-path name="cache" path="."/>\n</paths>\n',
    encoding="utf-8",
)
def xml_escape(s):
    return s.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;").replace("\\", "\\\\").replace("'", "\\'").replace('"', '\\"')


translations = {f.stem: json.loads(f.read_text(encoding="utf-8")) for f in sorted((repo / "i18n" / "translations").glob("*.json"))}
for code, data in translations.items():
    ui = data.get("ui", {})
    folder = "values" if code == "en" else "values-" + code
    res_dir = main_dir / "res" / folder
    res_dir.mkdir(parents=True, exist_ok=True)
    label = ui.get("a11yLabel", translations["en"]["ui"]["a11yLabel"])
    desc = ui.get("a11yDesc", translations["en"]["ui"]["a11yDesc"])
    (res_dir / "wolium_a11y.xml").write_text(
        '<?xml version="1.0" encoding="utf-8"?>\n<resources>\n'
        f'    <string name="wolium_a11y_label">{xml_escape(label)}</string>\n'
        f'    <string name="wolium_a11y_desc">{xml_escape(desc)}</string>\n'
        "</resources>\n",
        encoding="utf-8",
    )

(xml_dir / "browser_service.xml").write_text((here / "android" / "browser_service.xml").read_text(encoding="utf-8"), encoding="utf-8")

kt = next(main_dir.glob("kotlin/**/MainActivity.kt"))
package = re.search(r"^package\s+(\S+)", kt.read_text(encoding="utf-8"), re.M).group(1)
kt.write_text((here / "android" / "MainActivity.kt.tpl").read_text(encoding="utf-8").replace("__PACKAGE__", package), encoding="utf-8")
(kt.parent / "ApiService.kt").write_text((here / "android" / "ApiService.kt.tpl").read_text(encoding="utf-8").replace("__PACKAGE__", package), encoding="utf-8")
(kt.parent / "P2pStore.kt").write_text((here / "android" / "P2pStore.kt.tpl").read_text(encoding="utf-8").replace("__PACKAGE__", package), encoding="utf-8")
(kt.parent / "SyncWorker.kt").write_text((here / "android" / "SyncWorker.kt.tpl").read_text(encoding="utf-8").replace("__PACKAGE__", package), encoding="utf-8")
(kt.parent / "BrowserService.kt").write_text((here / "android" / "BrowserService.kt.tpl").read_text(encoding="utf-8").replace("__PACKAGE__", package), encoding="utf-8")

merged = {}
for f in sorted((repo / "i18n" / "translations").glob("*.json")):
    merged[f.stem] = json.loads(f.read_text(encoding="utf-8"))["ui"]
assets = main_dir / "assets"
assets.mkdir(parents=True, exist_ok=True)
(assets / "strings.json").write_text(json.dumps(merged, ensure_ascii=False), encoding="utf-8")
if STORE:
    (assets / "store").write_text("1", encoding="utf-8")
(assets / "widget.html").write_text((repo / "core" / "src" / "widget.html").read_text(encoding="utf-8"), encoding="utf-8")

app_gradle = root / "android" / "app" / "build.gradle.kts"
g = app_gradle.read_text(encoding="utf-8")
g = g.replace("versionCode = flutter.versionCode", 'versionCode = (System.getenv("WOLIUM_BUILD") ?: "").toIntOrNull() ?: flutter.versionCode')
g = g.replace("versionName = flutter.versionName", 'versionName = System.getenv("WOLIUM_VERSION") ?: flutter.versionName')
if "WOLIUM_KEYSTORE" not in g:
    signing = (
        "    signingConfigs {\n"
        '        create("wolium") {\n'
        '            val ks = System.getenv("WOLIUM_KEYSTORE")\n'
        "            if (ks != null) {\n"
        "                storeFile = file(ks)\n"
        '                storePassword = System.getenv("WOLIUM_KEYSTORE_PASSWORD")\n'
        '                keyAlias = System.getenv("WOLIUM_KEY_ALIAS")\n'
        '                keyPassword = System.getenv("WOLIUM_KEYSTORE_PASSWORD")\n'
        "            }\n"
        "        }\n"
        "    }\n\n"
    )
    g = g.replace("    buildTypes {", signing + "    buildTypes {", 1)
    g = re.sub(
        r'signingConfig = signingConfigs\.getByName\("debug"\)',
        'signingConfig = if (System.getenv("WOLIUM_KEYSTORE") != null) signingConfigs.getByName("wolium") else signingConfigs.getByName("debug")',
        g,
        count=1,
    )
    g = re.sub(
        r'(signingConfig = if \(System\.getenv\("WOLIUM_KEYSTORE"\)[^\n]*\n)',
        lambda m: m.group(1) + "            isMinifyEnabled = false\n            isShrinkResources = false\n",
        g,
        count=1,
    )
g += '\ndependencies {\n    implementation("androidx.work:work-runtime-ktx:2.9.1")\n    implementation("androidx.core:core-ktx:1.13.1")\n}\n'
app_gradle.write_text(g, encoding="utf-8")

root_gradle = root / "android" / "build.gradle.kts"
gtext = root_gradle.read_text(encoding="utf-8")
if "lintVital" not in gtext:
    gtext += """
subprojects {
  tasks.configureEach {
    if (name.startsWith("lintVital")) enabled = false
  }
}
"""
    root_gradle.write_text(gtext, encoding="utf-8")

try:
    from PIL import Image

    src = Image.open(icon).convert("RGBA")
    for name, size in (("mdpi", 48), ("hdpi", 72), ("xhdpi", 96), ("xxhdpi", 144), ("xxxhdpi", 192)):
        target = main_dir / "res" / f"mipmap-{name}"
        target.mkdir(parents=True, exist_ok=True)
        src.resize((size, size), Image.LANCZOS).save(target / "ic_launcher.png")
except ImportError:
    pass
