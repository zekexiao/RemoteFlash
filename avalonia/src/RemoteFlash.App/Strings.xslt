<?xml version="1.0" encoding="utf-8"?>
<xsl:stylesheet version="1.0" xmlns:xsl="http://www.w3.org/1999/XSL/Transform">
  <xsl:output method="text" />
  <xsl:template match="/root">
    <xsl:text>// &lt;auto-generated /&gt;
#nullable enable

using System.Resources;

namespace RemoteFlash.App;

public static class Strings
{
    private static readonly ResourceManager Resources = new(typeof(Strings).FullName!, typeof(Strings).Assembly);

    internal static string Format(string format, params object?[] args) =&gt;
        string.Format(AppLocalization.Culture, format, args);

</xsl:text>
    <xsl:for-each select="data">
      <xsl:text>    public static string @</xsl:text>
      <xsl:value-of select="@name" />
      <xsl:text> =&gt; Resources.GetString(nameof(@</xsl:text>
      <xsl:value-of select="@name" />
      <xsl:text>), AppLocalization.Culture)!;&#10;</xsl:text>
    </xsl:for-each>
    <xsl:text>}&#10;</xsl:text>
  </xsl:template>
</xsl:stylesheet>
