using System.Net;
using Xunit;

namespace Remoteflash.Master.Tests;

public sealed class SchedulingTests
{
    private static ForwarderCandidate Node(string key, string region, int load) => new(key, region, load);

    [Fact]
    public void PrefersMatchingRegionThenLowestLoad()
    {
        ForwarderCandidate[] nodes =
        [
            Node("10.0.0.1:47811", "bj", 0),
            Node("10.0.0.2:47811", "sh", 9),
            Node("10.0.0.3:47811", "sh", 3),
        ];
        int next = 0;
        Assert.Equal(2, ForwarderScheduler.Pick(nodes, "sh", "sh", ref next));
        Assert.Equal(2, ForwarderScheduler.Pick(nodes, "SH", "", ref next));
        // A forwarder in the host's region beats one in neither region.
        Assert.Equal(2, ForwarderScheduler.Pick(nodes, "sh", "gz", ref next));
        // No region information: lowest load wins.
        Assert.Equal(0, ForwarderScheduler.Pick(nodes, "", "", ref next));
    }

    [Fact]
    public void MatchingBothEndsBeatsLoad()
    {
        ForwarderCandidate[] nodes = [Node("a", "sh", 50), Node("b", "bj", 0)];
        int next = 0;
        Assert.Equal(0, ForwarderScheduler.Pick(nodes, "sh", "sh", ref next));
        Assert.Equal(1, ForwarderScheduler.Pick(nodes, "sh", "bj", ref next));
    }

    [Fact]
    public void RoundRobinsAmongTiesInKeyOrder()
    {
        ForwarderCandidate[] nodes = [Node("b", "", 1), Node("a", "", 1), Node("c", "", 2)];
        int next = 0;
        int[] picks = [.. Enumerable.Range(0, 4).Select(_ => ForwarderScheduler.Pick(nodes, "", "", ref next))];
        Assert.Equal([1, 0, 1, 0], picks);
        Assert.Equal(-1, ForwarderScheduler.Pick([], "", "", ref next));
    }

    [Fact]
    public void RegionMapUsesLongestPrefix()
    {
        RegionMap map = RegionMap.Parse("sh=10.0.0.0/8, sh-lab=10.1.0.0/16,bj=192.168.0.0/16");
        Assert.Equal(3, map.Count);
        Assert.Equal("sh", map.Resolve(IPAddress.Parse("10.2.3.4")));
        Assert.Equal("sh-lab", map.Resolve(IPAddress.Parse("10.1.3.4")));
        Assert.Equal("bj", map.Resolve(IPAddress.Parse("::ffff:192.168.1.1")));
        Assert.Equal("", map.Resolve(IPAddress.Parse("8.8.8.8")));
        Assert.Equal("", map.Resolve(null));
        Assert.Throws<ConfigException>(() => RegionMap.Parse("sh"));
        Assert.Throws<ConfigException>(() => RegionMap.Parse("bad region=10.0.0.0/8"));
        Assert.Throws<ConfigException>(() => RegionMap.Parse("sh=10.0.0.0/33"));
    }
}
