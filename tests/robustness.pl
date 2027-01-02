#!/usr/bin/env perl
# Runs i3status once per case against hostile or unusual input files.
use strict;
use warnings;
use File::Temp qw(tempdir);
use POSIX qw(mkfifo);

my $i3status = shift or die "usage: $0 <i3status>\n";
my $dir = tempdir(CLEANUP => 1);
my $failed = 0;

sub write_file {
    my ($name, $content) = @_;
    open(my $fh, '>', "$dir/$name") or die "$name: $!";
    print $fh $content;
    close($fh);
}

sub check {
    my ($name, $module, $settings, $expected) = @_;
    write_file('conf', qq(general {\n output_format = "none"\n}\norder += "$module"\n$module {\n$settings\n}\n));
    # timeout(1) turns a blocking read into a failure instead of a hang.
    my $got = `timeout 10 '$i3status' --run-once -c '$dir/conf'`;
    my $status = $?;
    chomp($got);
    return if $status == 0 && $got eq $expected;
    print "$name: expected '$expected', got '$got' (status $status)\n";
    $failed = 1;
}

sub battery {
    my ($name, $uevent, $expected, $number, $path) = @_;
    write_file('bat0', join('', map { "POWER_SUPPLY_$_\n" } @$uevent));
    $number //= 0;
    $path //= "$dir/bat%d";
    check($name, "battery $number",
          qq(format = "%percentage|%remaining"\nhide_seconds = false\nformat_percentage = "%.00f%s"\nformat_down = "down"\npath = "$path"),
          $expected);
}

# 596523:14:07 is INT_MAX seconds.
battery('huge time estimate',
        ['STATUS=Discharging', 'ENERGY_NOW=2000000000', 'ENERGY_FULL=2000000000', 'POWER_NOW=1'],
        '100%|596523:14:07');
battery('most negative current',
        ['STATUS=Unknown', 'CHARGE_NOW=1000', 'CHARGE_FULL=2000', 'CURRENT_NOW=-2147483648'],
        '50%|00:00:00');
battery('time to empty overflow',
        ['STATUS=Discharging', 'CAPACITY=5', 'TIME_TO_EMPTY_NOW=100000000'],
        '5%|596523:14:07');
battery('huge voltage and charge',
        ['STATUS=Unknown', 'CHARGE_NOW=2000000000', 'CHARGE_FULL=2000000000', 'VOLTAGE_NOW=2000000000'],
        '100%|');
battery('format characters in path', ['CAPACITY=5'], 'down', 0, "$dir/%s%s%n");
battery('battery removed', ['CAPACITY=5'], 'down', 'all', "$dir/gone%d");

mkfifo("$dir/fifo", 0600) or die "mkfifo: $!";
check('FIFO without writer', 'read_file x',
      qq(format = "[%content]"\npath = "$dir/fifo"), '[]');

write_file('text', "hello\n");
# Under a memory limit, honoring this value literally would fail.
if (!`grep -l __asan_init '$i3status'`) {
    write_file('wrapper', "#!/bin/sh\nulimit -v 1000000\nexec '$i3status' \"\$\@\"\n");
    chmod(0755, "$dir/wrapper");
    my $real = $i3status;
    $i3status = "$dir/wrapper";
    check('huge max_characters', 'read_file x',
          qq(format = "%content"\nmax_characters = 2000000000\npath = "$dir/text"), 'hello');
    $i3status = $real;
}

write_file('utf8', "\xc3\xa9\xc3\xa9");
check('truncated UTF-8 character', 'read_file x',
      qq(format = "%content"\nmax_characters = 3\npath = "$dir/utf8"), "\xc3\xa9");
write_file('long', 'a' . "\xc3\xa9" x 3000);
check('UTF-8 at end of output buffer', 'read_file x',
      qq(format = "xx%content"\nmax_characters = 4096\npath = "$dir/long"), 'xxa' . "\xc3\xa9" x 2046);

# Always critical if the threshold saturates, never if it wraps around to zero.
check('huge memory threshold', 'memory',
      qq(format = "ok"\nformat_degraded = "low"\nthreshold_critical = "17179869184G"), 'low');

# Values above 4 GiB must not wrap around on 32-bit systems.
if (open(my $meminfo, '<', '/proc/meminfo')) {
    my ($total) = map { /^MemTotal:\s+(\d+)/ ? $1 : () } <$meminfo>;
    check('total memory', 'memory', qq(format = "%total"\nunit = "KiB"\ndecimals = 0), "$total KiB");
}

# A negative threshold must not turn into a huge one.
check('negative memory threshold', 'memory',
      qq(format = "ok"\nformat_degraded = "low"\nthreshold_critical = "-1G"), 'ok');

# The closing tag has to survive truncation of the text before it.
write_file('conf', qq(general {\n output_format = "xmobar"\n}\norder += "read_file x"\n)
    . qq(read_file x {\n format = "xx%content"\n max_characters = 4096\n path = "$dir/long"\n}\n));
my $colored = `timeout 10 '$i3status' --run-once -c '$dir/conf'`;
if ($colored !~ m{^<fc=#00FF00>xxa(\xc3\xa9)+</fc>\n$}) {
    print "color tag lost or character split\n";
    $failed = 1;
}

# Settings without effect are reported, but i3status keeps running.
sub warned {
    my ($module, $settings, $pattern) = @_;
    write_file('conf', qq(general { output_format = "none" }\norder += "$module"\n$module {\n$settings\n}\n));
    my $got = `timeout 10 '$i3status' --run-once -c '$dir/conf' 2>&1`;
    return if $? == 0 && $got =~ $pattern;
    print "$module $settings: no warning (status $?): $got\n";
    $failed = 1;
}
warned('memory', 'threshold_critical = "10X"', qr/invalid threshold_critical/);
warned('memory', 'unit = "parsec"', qr/unknown memory unit/);
warned('memory', 'decimals = 99', qr/outside 0 to 4/);
warned('read_file x', qq(max_characters = -1\npath = "$dir/text"), qr/outside 0 to 4095/);

check('missing file', 'read_file x', qq(format_bad = "bad %errno"\npath = "$dir/none"), 'bad 2');
write_file('nul', "ab\0cd");
check('NUL byte ends the content', 'read_file x', qq(format = "%content"\npath = "$dir/nul"), 'ab');
write_file('secret', 'x');
chmod(0, "$dir/secret");
# root can read the file anyway.
if (!-r "$dir/secret") {
    check('permission denied', 'read_file x', qq(format_bad = "bad %errno"\npath = "$dir/secret"), 'bad 13');
}

sub run_watch {
    my ($name, $pidfile, $expected) = @_;
    check("run_watch $name", 'run_watch x', qq(format = "%status"\npidfile = "$pidfile"), $expected);
}
write_file('pid-ok', "  $$\n");
write_file('pid-empty', '');
write_file('pid-negative', "-1\n");
write_file('pid-zero', "0\n");
write_file('pid-junk', "$$ x\n");
write_file('pid-huge', "99999999999999999999\n");
write_file('pid-long', $$ . ' ' x 100 . "x\n");
write_file('pid-nul', "$$\0x");
run_watch('valid', "$dir/pid-ok", 'yes');
run_watch($_, "$dir/pid-$_", 'no') for qw(empty negative zero junk huge long nul);
run_watch('missing', "$dir/pid-none", 'no');
run_watch('directory', $dir, 'no');
run_watch('FIFO', "$dir/fifo", 'no');
write_file('multi1', "junk\n");
write_file('multi2', "$$\n");
run_watch('later match is valid', "$dir/multi*", 'yes');
check('run_watch without pidfile', 'run_watch x', 'format = "%status"', 'no');

# A write error must end the program instead of being ignored.
if (-w '/dev/full') {
    write_file('conf', qq(general { output_format = "none"\n interval = 1 }\norder += "read_file x"\nread_file x { path = "$dir/text" }\n));
    system("timeout 10 '$i3status' -c '$dir/conf' >/dev/full 2>'$dir/err'");
    if ($? >> 8 != 1) {
        print "write error: status $?\n";
        $failed = 1;
    }
}

# Refresh signals while the reader is slow must neither lose output nor end it.
if ($^O eq 'linux') {
    write_file('big', 'y' x 4000);
    write_file('conf', qq(general { output_format = "none"\n interval = 1 }\norder += "read_file x"\n)
        . qq(read_file x { format = "%content"\n max_characters = 4000\n path = "$dir/big" }\n));
    pipe(my $reader, my $writer) or die "pipe: $!";
    # F_SETPIPE_SZ, so that the second line already blocks.
    fcntl($writer, 1031, 4096) or die "fcntl: $!";
    my $pid = fork() // die "fork: $!";
    if ($pid == 0) {
        close($reader);
        open(STDOUT, '>&', $writer) or die;
        exec($i3status, '-c', "$dir/conf") or die;
    }
    close($writer);
    sleep(2);
    for (1 .. 5) {
        kill('USR1', $pid);
        select(undef, undef, undef, 0.1);
    }
    local $SIG{ALRM} = sub { kill('KILL', $pid); die "timeout reading output\n" };
    alarm(20);
    for (1 .. 5) {
        my $line = <$reader>;
        next if defined($line) && $line eq ('y' x 4000) . "\n";
        print "output lost after SIGUSR1: got ", length($line // ''), " bytes\n";
        $failed = 1;
        last;
    }
    alarm(0);
    # A reader which goes away ends the program.
    close($reader);
    $SIG{ALRM} = sub { kill('KILL', $pid); };
    alarm(10);
    waitpid($pid, 0);
    alarm(0);
    if ($? >> 8 != 1) {
        print "closed pipe: status $?\n";
        $failed = 1;
    }
}

sub rejected {
    my ($name, $config) = @_;
    write_file('conf', $config);
    my $got = `timeout 10 '$i3status' --run-once -c '$dir/conf' 2>&1`;
    return if $? >> 8 == 1 && $got =~ /invalid|out of range/i;  # libconfuse catches it on 32-bit
    print "$name: not rejected (status $?): $got\n";
    $failed = 1;
}

for (['battery 0', 'format_percentage', '%s%s%s'], ['battery 0', 'format_percentage', '%n'],
     ['wireless lo', 'format_quality', '%s'], ['wireless lo', 'format_bitrate', '%*d']) {
    my ($module, $option, $value) = @$_;
    rejected("$option $value", qq(general { output_format = "none" }\norder += "$module"\n$module { $option = "$value" }\n));
}
rejected('huge interval', qq(general {\n output_format = "none"\n interval = 4294967297\n}\norder += "read_file x"\nread_file x { path = "$dir/text" }\n));

# Optional second argument: library which shortens and interrupts every read().
if (my $shim = shift) {
    write_file('short', "0123456789\n");
    local $ENV{LD_PRELOAD} = $shim;
    write_file('pid-short', "$$\n");
    run_watch('short and interrupted reads', "$dir/pid-short", 'yes');
    check('short and interrupted reads', 'read_file x',
          qq(format = "%content"\npath = "$dir/short"), '0123456789');
}

exit $failed;
