import 'dart:io';
import 'package:flutter/material.dart';
import 'package:flutter_svg/flutter_svg.dart';
import 'haptics.dart';

const cPrimary = Color(0xFF80E0F5);
const cMuted = Color(0xFFADB0B3);
const cBg = Color(0xFF23272A);
const cBorder = Color(0xFF2B3137);
const cPanel = Color(0xEB23272A);
const cSoft = Color(0x1F80E0F5);
const cDanger = Color(0xFFF23F43);
const cWarn = Color(0xFFF0B232);
const cOk = Color(0xFF3BA55D);
const cOpen = Color(0xFF80E0F5);

const rLg = 18.0;
const rMd = 14.0;
const rSm = 12.0;

BorderSide get line => const BorderSide(color: cBorder);

ThemeData buildTheme() {
  final scheme = ColorScheme.fromSeed(
    seedColor: cPrimary,
    brightness: Brightness.dark,
    primary: cPrimary,
    onPrimary: cBg,
    surface: cBg,
    onSurface: cPrimary,
    error: cDanger,
  );
  return ThemeData(
    useMaterial3: true,
    colorScheme: scheme,
    scaffoldBackgroundColor: cBg,
    canvasColor: cBg,
    dividerColor: cBorder,
    dividerTheme: const DividerThemeData(color: cBorder, thickness: 1),
    hoverColor: const Color(0x2280E0F5),
    scrollbarTheme: ScrollbarThemeData(
      thickness: WidgetStateProperty.all(12),
      crossAxisMargin: 0,
      mainAxisMargin: 0,
      radius: const Radius.circular(6),
      interactive: true,
      thumbColor: WidgetStateProperty.resolveWith((s) => s.contains(WidgetState.dragged) || s.contains(WidgetState.hovered) ? const Color(0xAA80E0F5) : const Color(0x6680E0F5)),
    ),
    fontFamily: 'Segoe UI',
    textTheme: Typography.material2021().white.apply(bodyColor: cPrimary, displayColor: cPrimary),
    filledButtonTheme: FilledButtonThemeData(
      style: FilledButton.styleFrom(
        backgroundColor: cPrimary,
        foregroundColor: cBg,
        minimumSize: const Size(0, 40),
        shape: RoundedRectangleBorder(borderRadius: BorderRadius.circular(rMd)),
        textStyle: const TextStyle(fontWeight: FontWeight.w800),
        enabledMouseCursor: SystemMouseCursors.click,
        disabledMouseCursor: SystemMouseCursors.basic,
      ),
    ),
    outlinedButtonTheme: OutlinedButtonThemeData(
      style: OutlinedButton.styleFrom(
        enabledMouseCursor: SystemMouseCursors.click,
        disabledMouseCursor: SystemMouseCursors.basic,
      ),
    ),
    textButtonTheme: TextButtonThemeData(
      style: TextButton.styleFrom(
        foregroundColor: cMuted,
        minimumSize: const Size(0, 40),
        shape: RoundedRectangleBorder(borderRadius: BorderRadius.circular(rMd)),
        enabledMouseCursor: SystemMouseCursors.click,
        disabledMouseCursor: SystemMouseCursors.basic,
      ),
    ),
    switchTheme: SwitchThemeData(
      thumbColor: WidgetStateProperty.resolveWith((s) => s.contains(WidgetState.selected) ? cBg : cMuted),
      trackColor: WidgetStateProperty.resolveWith((s) => s.contains(WidgetState.selected) ? cPrimary : cBorder),
      trackOutlineColor: WidgetStateProperty.all(cBorder),
      mouseCursor: WidgetStateProperty.resolveWith((s) => s.contains(WidgetState.disabled) ? SystemMouseCursors.basic : SystemMouseCursors.click),
    ),
    textSelectionTheme: const TextSelectionThemeData(
      selectionColor: Color(0x4480E0F5),
      cursorColor: cPrimary,
      selectionHandleColor: cPrimary,
    ),
  );
}

Widget noSelect(Widget child) => SelectionContainer.disabled(
      child: DefaultSelectionStyle(mouseCursor: MouseCursor.defer, child: child),
    );

class Panel extends StatelessWidget {
  const Panel({super.key, required this.child, this.padding = const EdgeInsets.all(16)});

  final Widget child;
  final EdgeInsets padding;

  @override
  Widget build(BuildContext context) {
    return Container(
      padding: padding,
      decoration: BoxDecoration(
        color: cPanel,
        borderRadius: BorderRadius.circular(rLg),
        border: Border.fromBorderSide(line),
      ),
      child: child,
    );
  }
}

Widget copyOnlyMenu(BuildContext context, SelectableRegionState state) {
  if (Platform.isAndroid) {
    return AdaptiveTextSelectionToolbar.selectableRegion(selectableRegionState: state);
  }
  final items = state.contextMenuButtonItems.where((i) => i.type == ContextMenuButtonType.copy).toList();
  if (items.isEmpty) return const SizedBox.shrink();
  return AdaptiveTextSelectionToolbar.buttonItems(anchors: state.contextMenuAnchors, buttonItems: items);
}

Widget selectableRegion(Widget child) => DefaultSelectionStyle(
      mouseCursor: SystemMouseCursors.basic,
      child: SelectionArea(
        contextMenuBuilder: copyOnlyMenu,
        child: child,
      ),
    );

class HoverBox extends StatefulWidget {
  const HoverBox({super.key, required this.builder, this.onTap, this.onTapAt});

  final Widget Function(bool hovered) builder;
  final VoidCallback? onTap;
  final ValueChanged<Offset>? onTapAt;

  @override
  State<HoverBox> createState() => _HoverBoxState();
}

class _HoverBoxState extends State<HoverBox> {
  bool hovered = false;

  @override
  Widget build(BuildContext context) {
    final active = widget.onTap != null || widget.onTapAt != null;
    final w = MouseRegion(
      cursor: !active ? MouseCursor.defer : SystemMouseCursors.click,
      onEnter: (_) => setState(() => hovered = true),
      onExit: (_) => setState(() => hovered = false),
      child: GestureDetector(
        behavior: HitTestBehavior.opaque,
        onTapUp: !active
            ? null
            : (d) {
                buzz(0);
                widget.onTap?.call();
                widget.onTapAt?.call(d.globalPosition);
              },
        child: widget.builder(hovered),
      ),
    );
    if (!active) return w;
    return noSelect(DefaultSelectionStyle(mouseCursor: SystemMouseCursors.click, child: w));
  }
}

class NavItem extends StatelessWidget {
  const NavItem({super.key, required this.icon, required this.label, required this.active, required this.onTap});

  final String icon;
  final String label;
  final bool active;
  final VoidCallback onTap;

  @override
  Widget build(BuildContext context) {
    return HoverBox(
      onTap: onTap,
      builder: (hovered) => Container(
        width: double.infinity,
        padding: const EdgeInsets.symmetric(horizontal: 12, vertical: 11),
        decoration: BoxDecoration(
          color: hovered ? cPanel : const Color(0xC723272A),
          borderRadius: BorderRadius.circular(rMd),
          border: Border.all(color: active ? const Color(0x5980E0F5) : cBorder),
        ),
        child: Row(children: [
          Opacity(opacity: 0.85, child: SvgPicture.asset('assets/icons/$icon.svg', width: 18, height: 18)),
          const SizedBox(width: 12),
          Text(label, style: const TextStyle(fontWeight: FontWeight.w600)),
        ]),
      ),
    );
  }
}

Future<T?> showDragSheet<T>({
  required BuildContext context,
  required WidgetBuilder builder,
  Color backgroundColor = cBg,
}) {
  return showModalBottomSheet<T>(
    context: context,
    backgroundColor: backgroundColor,
    isDismissible: true,
    enableDrag: true,
    isScrollControlled: true,
    useSafeArea: true,
    shape: const RoundedRectangleBorder(borderRadius: BorderRadius.vertical(top: Radius.circular(16))),
    builder: (ctx) => SafeArea(
      top: false,
      child: Column(
        mainAxisSize: MainAxisSize.min,
        children: [
          Center(
            child: Container(
              width: 38,
              height: 4,
              margin: const EdgeInsets.only(top: 10, bottom: 6),
              decoration: BoxDecoration(
                color: cMuted.withValues(alpha: 0.45),
                borderRadius: BorderRadius.circular(99),
              ),
            ),
          ),
          Flexible(child: builder(ctx)),
        ],
      ),
    ),
  );
}

class SelectBox<T> extends StatelessWidget {
  const SelectBox({super.key, required this.value, required this.items, required this.onChanged, this.isExpanded = false});

  final T? value;
  final List<DropdownMenuItem<T>> items;
  final ValueChanged<T?> onChanged;
  final bool isExpanded;

  Future<void> _openSheet(BuildContext context) async {
    buzz(0);
    final picked = await showDragSheet<({T? value})>(
      context: context,
      builder: (ctx) => ListView(
        shrinkWrap: true,
        padding: const EdgeInsets.symmetric(vertical: 8),
        children: [
          for (final item in items)
            ListTile(
              selected: item.value == value,
              selectedColor: cPrimary,
              title: item.child,
              trailing: item.value == value ? const Icon(Icons.check, size: 18, color: cPrimary) : null,
              onTap: () {
                buzz(0);
                Navigator.pop(ctx, (value: item.value));
              },
            ),
        ],
      ),
    );
    if (picked != null) onChanged(picked.value);
  }

  @override
  Widget build(BuildContext context) {
    if (Platform.isAndroid) {
      context.findAncestorStateOfType<SelectRowState>()?.open = () => _openSheet(context);
      Widget? label;
      for (final item in items) {
        if (item.value == value) {
          label = item.child;
          break;
        }
      }
      label ??= items.isNotEmpty ? items.first.child : const SizedBox.shrink();
      return InkWell(
        onTap: () => _openSheet(context),
        borderRadius: BorderRadius.circular(rMd),
        child: Container(
          height: 40,
          padding: const EdgeInsets.symmetric(horizontal: 12),
          decoration: BoxDecoration(
            color: cPanel,
            borderRadius: BorderRadius.circular(rMd),
            border: Border.fromBorderSide(line),
          ),
          child: Row(mainAxisSize: isExpanded ? MainAxisSize.max : MainAxisSize.min, children: [
            if (isExpanded)
              Expanded(child: DefaultTextStyle(style: const TextStyle(color: cPrimary, fontWeight: FontWeight.w600), maxLines: 1, overflow: TextOverflow.ellipsis, child: label))
            else
              Flexible(child: DefaultTextStyle(style: const TextStyle(color: cPrimary, fontWeight: FontWeight.w600), maxLines: 1, overflow: TextOverflow.ellipsis, child: label)),
            const SizedBox(width: 4),
            const Icon(Icons.arrow_drop_down, color: cMuted),
          ]),
        ),
      );
    }
    return DefaultSelectionStyle(
      mouseCursor: SystemMouseCursors.click,
      child: HoverFill(
        builder: (hovered) => Container(
          height: 40,
          padding: const EdgeInsets.symmetric(horizontal: 12),
          decoration: BoxDecoration(
            color: hovered ? cSoft : cPanel,
            borderRadius: BorderRadius.circular(rMd),
            border: Border.fromBorderSide(line),
          ),
          child: DropdownButtonHideUnderline(
            child: DropdownButton<T>(
              value: value,
              items: items,
              isExpanded: isExpanded,
              onChanged: (v) {
                buzz(0);
                onChanged(v);
              },
              dropdownColor: cBg,
              borderRadius: BorderRadius.circular(rMd),
              iconEnabledColor: cMuted,
              style: const TextStyle(color: cPrimary, fontWeight: FontWeight.w600),
            ),
          ),
        ),
      ),
    );
  }
}

class HoverFill extends StatefulWidget {
  const HoverFill({super.key, required this.builder, this.cursor = SystemMouseCursors.click});

  final Widget Function(bool hovered) builder;
  final MouseCursor cursor;

  @override
  State<HoverFill> createState() => HoverFillState();
}

class HoverFillState extends State<HoverFill> {
  bool hovered = false;

  @override
  Widget build(BuildContext context) {
    return MouseRegion(
      cursor: widget.cursor,
      onEnter: (_) => setState(() => hovered = true),
      onExit: (_) => setState(() => hovered = false),
      child: widget.builder(hovered),
    );
  }
}

class EllipsisText extends StatelessWidget {
  const EllipsisText(this.text, {super.key, this.style});

  final String text;
  final TextStyle? style;

  @override
  Widget build(BuildContext context) {
    final w = Text(text, style: style, maxLines: 1, overflow: TextOverflow.ellipsis);
    if (text.length <= 8) return w;
    return Tooltip(
      message: text,
      triggerMode: Platform.isAndroid ? TooltipTriggerMode.longPress : TooltipTriggerMode.tap,
      showDuration: const Duration(seconds: 4),
      waitDuration: const Duration(milliseconds: 250),
      child: w,
    );
  }
}


class SelectRow extends StatefulWidget {
  const SelectRow({super.key, required this.child});

  final Widget child;

  @override
  State<SelectRow> createState() => SelectRowState();
}

class SelectRowState extends State<SelectRow> {
  VoidCallback? open;

  @override
  Widget build(BuildContext context) {
    return GestureDetector(
      behavior: HitTestBehavior.opaque,
      onTap: () => open?.call(),
      child: widget.child,
    );
  }
}

class ToggleRow extends StatefulWidget {
  const ToggleRow({super.key, required this.child});

  final Widget child;

  @override
  State<ToggleRow> createState() => ToggleRowState();
}

class ToggleRowState extends State<ToggleRow> {
  bool? value;
  ValueChanged<bool>? onChanged;
  bool hovered = false;

  @override
  Widget build(BuildContext context) {
    return MouseRegion(
      cursor: SystemMouseCursors.click,
      onEnter: (_) => setState(() => hovered = true),
      onExit: (_) => setState(() => hovered = false),
      child: GestureDetector(
        behavior: HitTestBehavior.opaque,
        onTap: () {
          final f = onChanged;
          final v = value;
          if (f != null && v != null) f(!v);
        },
        child: Container(
          decoration: BoxDecoration(color: hovered ? cSoft : Colors.transparent, borderRadius: BorderRadius.circular(rSm)),
          child: widget.child,
        ),
      ),
    );
  }
}

class TapSwitch extends StatelessWidget {
  const TapSwitch({super.key, required this.value, required this.onChanged});

  final bool value;
  final ValueChanged<bool>? onChanged;

  @override
  Widget build(BuildContext context) {
    final row = context.findAncestorStateOfType<ToggleRowState>();
    row?.value = value;
    row?.onChanged = onChanged;
    return Switch(value: value, onChanged: onChanged);
  }
}
