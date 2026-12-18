#!/usr/bin/perl
# SPDX-License-Identifier: Apache-2.0
#
# usage: deadline.pl SECONDS command [argument...]
#
# Runs the command in its own process group with stdin inherited. When the time
# is up the group gets TERM, then KILL 30 seconds later, and the status is 124.
# TERM, INT and HUP are passed to the group the same way (143, 130, 129), but
# KILL follows after 20 seconds, so that an inner bound kills its own group
# before an outer one kills it. That covers two levels, not three. Otherwise
# the command's status is returned. MAPPY_DEADLINE_GRACE overrides the
# 20-second grace, and the expiry grace is ten seconds more, so a control can
# prove the mechanism quickly; the shipped callers set nothing.
use strict;
use warnings;
use POSIX qw(setpgid WNOHANG);
use Time::HiRes qw(sleep time);

die "usage: deadline.pl SECONDS command [argument...]\n"
    unless @ARGV >= 2 && $ARGV[0] =~ /\A[1-9][0-9]*\z/;
my $seconds = shift @ARGV;
my $grace = 20;
if (defined $ENV{MAPPY_DEADLINE_GRACE}) {
    die "deadline: MAPPY_DEADLINE_GRACE must be a positive whole number\n"
        unless $ENV{MAPPY_DEADLINE_GRACE} =~ /\A[1-9][0-9]*\z/;
    $grace = $ENV{MAPPY_DEADLINE_GRACE};
}
my $expiry_grace = $grace + 10;

my $status;    # set once the group has been told to stop
my $received;
my %signal_status = (HUP => 129, INT => 130, TERM => 143);
for my $name (keys %signal_status) {
    $SIG{$name} = sub { $received //= $signal_status{$name} };
}

my $child = fork() // die "deadline: fork: $!\n";
if ($child == 0) {
    $SIG{$_} = 'DEFAULT' for keys %signal_status;
    setpgid(0, 0);
    exec { $ARGV[0] } @ARGV;
    warn "deadline: $ARGV[0]: $!\n";
    POSIX::_exit(127);
}
# Also set here, so the group exists before anything is sent to it.
setpgid($child, $child);

my $expires = time() + $seconds;
my ($kill_at, $result);
while (1) {
    if (!defined $result && waitpid($child, WNOHANG) == $child) {
        $result = $? & 127 ? 128 + ($? & 127) : $? >> 8;
    }
    # A stopped group is followed until it is empty, not just its leader.
    last if defined $result && !(defined $status && kill(0, -$child));
    # A forwarded signal, even after expiry, leaves at most the grace.
    $kill_at = time() + $grace
        if defined $received && defined $kill_at && $kill_at > time() + $grace;
    if (!defined $status) {
        $status = $received // (time() >= $expires ? 124 : undef);
        if (defined $status) {
            kill 'TERM', -$child;
            $kill_at = time() + (defined $received ? $grace : $expiry_grace);
        }
    } elsif (time() >= $kill_at) {
        kill 'KILL', -$child;
        waitpid($child, 0) unless defined $result;
        last;
    }
    sleep 0.1;
}
exit($status // $received // $result);
