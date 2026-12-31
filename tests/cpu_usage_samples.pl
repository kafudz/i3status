#!/usr/bin/env perl
# Feeds i3status a sequence of /proc/stat snapshots, one per update, and checks
# the cpu_usage output for each.
use strict;
use warnings;
use File::Temp qw(tempdir);

my $i3status = shift or die "usage: $0 <i3status>\n";
my $dir = tempdir(CLEANUP => 1);

sub write_file {
    my ($name, $content) = @_;
    open(my $fh, '>', "$dir/$name.tmp") or die "$name: $!";
    print $fh $content;
    close($fh);
    rename("$dir/$name.tmp", "$dir/$name") or die "rename: $!";
}

# Each argument is [cpu number, busy ticks, idle ticks].
sub stat_file {
    return "cpu  0 0 0 0\n" . join('', map { "cpu$_->[0] $_->[1] 0 0 $_->[2]\n" } @_) . "intr 0\n";
}

write_file('i3status.conf', <<"CONF");
general {
    output_format = "none"
    interval = 1
}
order += "cpu_usage"
cpu_usage {
    format = "%usage %cpu0 %cpu1"
    path = "$dir/stat"
}
CONF

my @steps = (
    ['first sample', stat_file([0, 100, 100], [1, 100, 100]), '50% 50% 50%'],
    ['normal delta', stat_file([0, 200, 100], [1, 100, 200]), '50% 100% 00%'],
    ['CPU goes offline', stat_file([0, 250, 150]), '50% 50% 00%'],
    ['CPU comes back', stat_file([0, 350, 150], [1, 900, 900]), '100% 100% 00%'],
    ['counter reset', stat_file([0, 10, 10], [1, 1000, 900]), '100% 00% 100%'],
    ['idle steps back', stat_file([0, 110, 5], [1, 1000, 1000]), '49% 100% 00%'],
    ['malformed line', "cpu  0 0 0 0\ncpu0 x\n", 'cant read cpu usage'],
    ['negative counter', stat_file([0, -1, 0]), 'cant read cpu usage'],
    ['huge CPU number', stat_file([999999999, 1, 1]), 'cant read cpu usage'],
    ['empty file', '', 'cant read cpu usage'],
    ['recovery keeps baseline', stat_file([0, 210, 5], [1, 1000, 1100]), '50% 100% 00%'],
    ['sparse high CPU number', stat_file([0, 210, 105], [1, 1000, 1200], [5000, 7, 7]), '00% 00% 00%'],
    ['high CPU number delta', stat_file([0, 210, 105], [1, 1000, 1200], [5000, 17, 7]), '100% 00% 00%'],
);

# user nice system idle iowait irq softirq steal
push @steps,
  ['iowait is idle', "cpu  0\ncpu0 260 0 0 105 50 0 0 0\n", '50% 50% 00%'],
  ['irq, softirq and steal are busy', "cpu  0\ncpu0 270 0 0 165 50 10 10 10\n", '40% 40% 00%'],
  ['iowait steps back', "cpu  0\ncpu0 370 0 0 165 40 10 10 10\n", '100% 100% 00%'];

write_file('stat', $steps[0][1]);
my $pid = open(my $out, '-|', $i3status, '-c', "$dir/i3status.conf") or die "start: $!";
my $failed = 0;
local $SIG{ALRM} = sub { kill('KILL', $pid); die "timeout waiting for i3status\n" };
alarm(45);
for my $i (0 .. $#steps) {
    my ($name, undef, $expected) = @{ $steps[$i] };
    my $line = <$out>;
    die "i3status exited\n" unless defined $line;
    write_file('stat', $steps[$i + 1][1]) if $i < $#steps;
    chomp($line);
    next if $line eq $expected;
    print "$name: expected '$expected', got '$line'\n";
    $failed = 1;
}
kill('TERM', $pid);
close($out);
exit $failed;
