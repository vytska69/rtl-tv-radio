using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;

namespace RTLTV;

/// Small helpers to build accessible WPF UI in code.
public static class Ui
{
    public static Button Btn(string text, Action onClick, string? help = null)
    {
        var b = new Button { Content = text, Padding = new Thickness(10, 4, 10, 4), Margin = new Thickness(3), MinWidth = 34 };
        b.Click += (_, _) => onClick();
        if (help != null) { b.ToolTip = help; AutomationProperties.SetName(b, help); }
        return b;
    }

    public static CheckBox Check(string text, bool value, Action<bool> changed)
    {
        var c = new CheckBox { Content = text, IsChecked = value, Margin = new Thickness(3, 5, 3, 5) };
        c.Checked += (_, _) => changed(true);
        c.Unchecked += (_, _) => changed(false);
        return c;
    }

    public static TextBlock Label(string text, double size = 13, bool bold = false) =>
        new() { Text = text, FontSize = size, FontWeight = bold ? FontWeights.SemiBold : FontWeights.Normal, Margin = new Thickness(3), TextWrapping = TextWrapping.Wrap };

    public static UIElement Labeled(string label, Control c)
    {
        AutomationProperties.SetName(c, label);
        var p = new DockPanel { Margin = new Thickness(0, 3, 0, 3) };
        var l = new Label { Content = label, Target = c, MinWidth = 150, VerticalAlignment = VerticalAlignment.Center };
        DockPanel.SetDock(l, Dock.Left);
        p.Children.Add(l);
        p.Children.Add(c);
        return p;
    }

    public static StackPanel Row(params UIElement[] items)
    {
        var p = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 2, 0, 2) };
        foreach (var i in items) p.Children.Add(i);
        return p;
    }

    public static TextBox ReadOnlyText(string text = "", bool multi = true) => new()
    {
        Text = text, IsReadOnly = true, TextWrapping = TextWrapping.Wrap, AcceptsReturn = multi,
        VerticalScrollBarVisibility = ScrollBarVisibility.Auto, FontFamily = new FontFamily("Consolas"), BorderThickness = new Thickness(1)
    };

    public static void Bind(UIElement e, Key key, ModifierKeys mods, Action a)
    {
        var cmd = new RoutedCommand();
        e.CommandBindings.Add(new CommandBinding(cmd, (_, _) => a()));
        e.InputBindings.Add(new KeyBinding(cmd, key, mods));
    }

    public static MenuItem Menu(string header, params object[] items)
    {
        var m = new MenuItem { Header = header };
        foreach (var i in items) m.Items.Add(i);
        return m;
    }

    public static MenuItem Item(string header, Action a, string? gesture = null)
    {
        var m = new MenuItem { Header = header, InputGestureText = gesture ?? "" };
        m.Click += (_, _) => a();
        return m;
    }

    /// Ask the screen reader (NVDA/JAWS/Narrator) to speak text via a UI Automation notification.
    public static void Announce(UIElement e, string text)
    {
        try
        {
            var peer = System.Windows.Automation.Peers.UIElementAutomationPeer.FromElement(e)
                       ?? System.Windows.Automation.Peers.UIElementAutomationPeer.CreatePeerForElement(e);
            peer?.RaiseNotificationEvent(System.Windows.Automation.AutomationNotificationKind.Other,
                System.Windows.Automation.AutomationNotificationProcessing.ImportantMostRecent, text, "rtltv");
        }
        catch { }
    }
}

/// List item showing a channel; ToString is what the screen reader reads.
public sealed class ChannelRow
{
    public required Channel Ch { get; init; }
    public required string Text { get; init; }
    public override string ToString() => Text;
}
