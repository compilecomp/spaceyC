# Recorded regressions

One manifest + source pair per fixed historical defect. Each note in
the manifest records the defect, the wave that fixed it, and what
the case pins. A regression case must fail against the pre-fix code.

Current entries: the three wave 4 fuzz/corpus findings
(undef/redefine dead body, object-like ## paste, stringize source
spacing) and the wave 2 spliced-directive-name defect.
