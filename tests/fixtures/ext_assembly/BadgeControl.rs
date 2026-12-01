module SampleBadgeControls;

import Aero.UI;

public static class BadgeMetrics
{
    public static string FormatVersion(int major, int minor)
    {
        return "EXT-V" + major + "." + minor;
    }
}

public class BadgeCard : ContentControl
{
    public string BadgeTag = "DEFAULT";

    public BadgeCard() : base()
    {
        this.Width = 220.0f;
        this.Height = 64.0f;
    }

    public override string GetTypeName()
    {
        return "BadgeCard";
    }

    public override bool SetPropertyValue(string propName, DependencyObject value)
    {
        if (propName == "BadgeTag")
        {
            this.BadgeTag = DependencyObject.UnboxString(value, "DEFAULT");
            return true;
        }
        return base.SetPropertyValue(propName, value);
    }

    public override DependencyObject GetPropertyValue(string propName)
    {
        if (propName == "BadgeTag")
        {
            return DependencyObject.BoxString(this.BadgeTag);
        }
        return base.GetPropertyValue(propName);
    }
}
