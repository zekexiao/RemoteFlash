import 'package:flutter/material.dart';

class GeistColors {
  static const ink = Color(0xFF171717);
  static const inkSecondary = Color(0xFF666666);
  static const inkTertiary = Color(0xFF999999);
  static const line = Color(0xFFEAEAEA);
  static const lineHover = Color(0xFFA3A3A3);
  static const accent = Color(0xFF0070F3);
  static const danger = Color(0xFFEE0000);
  static const pageBg = Color(0xFFFAFAFA);
  static const success = Color(0xFF2DA44E);
  static const successText = Color(0xFF1A7F37);
  static const successBg = Color(0xFFDAFBE1);
  static const successLine = Color(0xFFB4E2C1);
  static const warning = Color(0xFFE8A33D);
}

ThemeData buildGeistTheme() {
  return ThemeData(
    useMaterial3: true,
    brightness: Brightness.light,
    scaffoldBackgroundColor: GeistColors.pageBg,
    colorScheme: const ColorScheme.light(
      primary: GeistColors.accent,
      onPrimary: Colors.white,
      surface: Colors.white,
      onSurface: GeistColors.ink,
      error: GeistColors.danger,
      onError: Colors.white,
      outline: GeistColors.line,
    ),
    dividerColor: GeistColors.line,
    textSelectionTheme: const TextSelectionThemeData(
      cursorColor: GeistColors.accent,
      selectionColor: Color(0x330070F3),
      selectionHandleColor: GeistColors.accent,
    ),
    popupMenuTheme: PopupMenuThemeData(
      color: Colors.white,
      surfaceTintColor: Colors.transparent,
      shape: RoundedRectangleBorder(
        borderRadius: BorderRadius.circular(8),
        side: const BorderSide(color: GeistColors.line),
      ),
    ),
  );
}

class GeistCard extends StatelessWidget {
  final Widget child;
  final EdgeInsetsGeometry padding;
  const GeistCard({
    super.key,
    required this.child,
    this.padding = const EdgeInsets.all(18),
  });

  @override
  Widget build(BuildContext context) {
    return Container(
      decoration: BoxDecoration(
        color: Colors.white,
        borderRadius: BorderRadius.circular(10),
        border: Border.all(color: GeistColors.line),
      ),
      padding: padding,
      child: child,
    );
  }
}

class GeistFieldLabel extends StatelessWidget {
  final String text;
  const GeistFieldLabel(this.text, {super.key});

  @override
  Widget build(BuildContext context) {
    return Padding(
      padding: const EdgeInsets.only(bottom: 5),
      child: Text(
        text,
        style: const TextStyle(color: GeistColors.inkTertiary, fontSize: 11),
      ),
    );
  }
}

class GeistTextField extends StatelessWidget {
  final TextEditingController controller;
  final String? hint;
  final bool obscureText;
  final bool monospace;
  final bool enabled;
  final bool readOnly;
  final FocusNode? focusNode;
  final TextInputType? keyboardType;
  final ValueChanged<String>? onChanged;
  final ValueChanged<String>? onSubmitted;

  const GeistTextField({
    super.key,
    required this.controller,
    this.hint,
    this.obscureText = false,
    this.monospace = false,
    this.enabled = true,
    this.readOnly = false,
    this.focusNode,
    this.keyboardType,
    this.onChanged,
    this.onSubmitted,
  });

  OutlineInputBorder _border(Color color) {
    return OutlineInputBorder(
      borderRadius: BorderRadius.circular(6),
      borderSide: BorderSide(color: color),
    );
  }

  @override
  Widget build(BuildContext context) {
    return SizedBox(
      height: 44,
      child: TextField(
        controller: controller,
        obscureText: obscureText,
        enabled: enabled,
        readOnly: readOnly,
        focusNode: focusNode,
        keyboardType: keyboardType,
        onChanged: onChanged,
        onSubmitted: onSubmitted,
        style: TextStyle(
          color: readOnly ? GeistColors.inkSecondary : GeistColors.ink,
          fontSize: 14,
          fontFamily: monospace ? 'monospace' : null,
        ),
        decoration: InputDecoration(
          hintText: hint,
          hintStyle: TextStyle(
            color: GeistColors.inkTertiary,
            fontSize: 14,
            fontFamily: monospace ? 'monospace' : null,
          ),
          filled: true,
          fillColor: enabled ? Colors.white : GeistColors.pageBg,
          contentPadding: const EdgeInsets.symmetric(
            horizontal: 12,
            vertical: 12,
          ),
          border: _border(GeistColors.line),
          enabledBorder: _border(GeistColors.line),
          focusedBorder: _border(GeistColors.accent),
          disabledBorder: _border(GeistColors.line),
        ),
      ),
    );
  }
}

class GeistPrimaryButton extends StatelessWidget {
  final String text;
  final VoidCallback? onPressed;
  const GeistPrimaryButton({
    super.key,
    required this.text,
    required this.onPressed,
  });

  @override
  Widget build(BuildContext context) {
    return SizedBox(
      width: double.infinity,
      height: 44,
      child: ElevatedButton(
        onPressed: onPressed,
        style: ButtonStyle(
          elevation: const WidgetStatePropertyAll(0),
          backgroundColor: WidgetStateProperty.resolveWith((states) {
            if (states.contains(WidgetState.disabled)) {
              return const Color(0xFFF5F5F5);
            }
            if (states.contains(WidgetState.pressed)) {
              return const Color(0xFF383838);
            }
            return Colors.black;
          }),
          foregroundColor: WidgetStateProperty.resolveWith((states) {
            if (states.contains(WidgetState.disabled)) {
              return GeistColors.inkTertiary;
            }
            return Colors.white;
          }),
          shape: const WidgetStatePropertyAll(
            RoundedRectangleBorder(
              borderRadius: BorderRadius.all(Radius.circular(6)),
            ),
          ),
          textStyle: const WidgetStatePropertyAll(
            TextStyle(fontSize: 14, fontWeight: FontWeight.w600),
          ),
        ),
        child: Text(text),
      ),
    );
  }
}

/// Compact button used for row actions and dialog footers. Primary fills with
/// the ink colour; the secondary variant is bordered white like the desktop
/// control center's GeistButton.
class GeistSmallButton extends StatelessWidget {
  final String text;
  final VoidCallback? onPressed;
  final bool primary;

  const GeistSmallButton({
    super.key,
    required this.text,
    required this.onPressed,
    this.primary = false,
  });

  @override
  Widget build(BuildContext context) {
    final enabled = onPressed != null;
    return SizedBox(
      height: 34,
      child: Material(
        color: !enabled
            ? const Color(0xFFF5F5F5)
            : (primary ? GeistColors.ink : Colors.white),
        borderRadius: BorderRadius.circular(6),
        child: InkWell(
          borderRadius: BorderRadius.circular(6),
          onTap: onPressed,
          child: Container(
            padding: const EdgeInsets.symmetric(horizontal: 12),
            alignment: Alignment.center,
            decoration: BoxDecoration(
              borderRadius: BorderRadius.circular(6),
              border: Border.all(
                color: primary || !enabled ? Colors.transparent : GeistColors.line,
              ),
            ),
            child: Text(
              text,
              style: TextStyle(
                color: !enabled
                    ? GeistColors.inkTertiary
                    : (primary ? Colors.white : GeistColors.inkSecondary),
                fontSize: 13,
                fontWeight: FontWeight.w500,
              ),
            ),
          ),
        ),
      ),
    );
  }
}

class GeistSectionHeader extends StatelessWidget {
  final String title;
  final String? subtitle;
  const GeistSectionHeader(this.title, {super.key, this.subtitle});

  @override
  Widget build(BuildContext context) {
    return Column(
      crossAxisAlignment: CrossAxisAlignment.start,
      children: [
        Text(
          title,
          style: const TextStyle(
            color: GeistColors.ink,
            fontSize: 13,
            fontWeight: FontWeight.w600,
          ),
        ),
        if (subtitle != null) ...[
          const SizedBox(height: 2),
          Text(
            subtitle!,
            style: const TextStyle(
              color: GeistColors.inkTertiary,
              fontSize: 11,
            ),
          ),
        ],
      ],
    );
  }
}

class GeistDestination {
  final IconData icon;
  final String label;
  const GeistDestination({required this.icon, required this.label});
}

class GeistBottomNavigationBar extends StatelessWidget {
  final int selectedIndex;
  final ValueChanged<int> onSelected;
  final List<GeistDestination> destinations;

  const GeistBottomNavigationBar({
    super.key,
    required this.selectedIndex,
    required this.onSelected,
    required this.destinations,
  });

  @override
  Widget build(BuildContext context) {
    return Container(
      decoration: const BoxDecoration(
        color: Colors.white,
        border: Border(top: BorderSide(color: GeistColors.line)),
      ),
      child: SafeArea(
        top: false,
        child: SizedBox(
          height: 62,
          child: Row(
            children: [
              for (var i = 0; i < destinations.length; i++)
                Expanded(
                  child: Padding(
                    padding: const EdgeInsets.symmetric(
                      horizontal: 8,
                      vertical: 6,
                    ),
                    child: _GeistNavItem(
                      destination: destinations[i],
                      active: i == selectedIndex,
                      onTap: () => onSelected(i),
                    ),
                  ),
                ),
            ],
          ),
        ),
      ),
    );
  }
}

class _GeistNavItem extends StatelessWidget {
  final GeistDestination destination;
  final bool active;
  final VoidCallback onTap;

  const _GeistNavItem({
    required this.destination,
    required this.active,
    required this.onTap,
  });

  @override
  Widget build(BuildContext context) {
    final color = active ? GeistColors.ink : GeistColors.inkSecondary;
    return Material(
      color: active ? const Color(0xFFF0F0F0) : Colors.transparent,
      borderRadius: BorderRadius.circular(8),
      child: InkWell(
        borderRadius: BorderRadius.circular(8),
        onTap: onTap,
        child: Column(
          mainAxisAlignment: MainAxisAlignment.center,
          children: [
            Icon(destination.icon, size: 19, color: color),
            const SizedBox(height: 2),
            Text(
              destination.label,
              style: TextStyle(
                color: color,
                fontSize: 11,
                fontWeight: active ? FontWeight.w600 : FontWeight.w400,
              ),
            ),
          ],
        ),
      ),
    );
  }
}

class GeistSegment<T> {
  final T value;
  final String label;
  const GeistSegment(this.value, this.label);
}

class GeistSegmentedControl<T> extends StatelessWidget {
  final List<GeistSegment<T>> segments;
  final T selected;
  final ValueChanged<T> onChanged;

  const GeistSegmentedControl({
    super.key,
    required this.segments,
    required this.selected,
    required this.onChanged,
  });

  @override
  Widget build(BuildContext context) {
    return Container(
      height: 38,
      padding: const EdgeInsets.all(2),
      decoration: BoxDecoration(
        color: Colors.white,
        borderRadius: BorderRadius.circular(7),
        border: Border.all(color: GeistColors.line),
      ),
      child: Row(
        children: [
          for (final segment in segments)
            Expanded(
              child: _GeistSegmentButton<T>(
                segment: segment,
                active: segment.value == selected,
                onTap: () => onChanged(segment.value),
              ),
            ),
        ],
      ),
    );
  }
}

class _GeistSegmentButton<T> extends StatelessWidget {
  final GeistSegment<T> segment;
  final bool active;
  final VoidCallback onTap;

  const _GeistSegmentButton({
    required this.segment,
    required this.active,
    required this.onTap,
  });

  @override
  Widget build(BuildContext context) {
    return Padding(
      padding: const EdgeInsets.symmetric(horizontal: 1),
      child: Material(
        color: active ? GeistColors.ink : Colors.transparent,
        borderRadius: BorderRadius.circular(5),
        child: InkWell(
          borderRadius: BorderRadius.circular(5),
          onTap: onTap,
          child: Center(
            child: Text(
              segment.label,
              style: TextStyle(
                color: active ? Colors.white : GeistColors.inkSecondary,
                fontSize: 12,
                fontWeight: active ? FontWeight.w600 : FontWeight.w400,
              ),
            ),
          ),
        ),
      ),
    );
  }
}

class GeistIconButton extends StatelessWidget {
  final IconData icon;
  final String tooltip;
  final VoidCallback? onPressed;
  final Color? color;

  const GeistIconButton({
    super.key,
    required this.icon,
    required this.tooltip,
    this.onPressed,
    this.color,
  });

  @override
  Widget build(BuildContext context) {
    return IconButton(
      onPressed: onPressed,
      tooltip: tooltip,
      icon: Icon(icon, size: 18),
      color: color ?? GeistColors.inkTertiary,
      padding: EdgeInsets.zero,
      constraints: const BoxConstraints(minWidth: 34, minHeight: 34),
      splashRadius: 18,
    );
  }
}
