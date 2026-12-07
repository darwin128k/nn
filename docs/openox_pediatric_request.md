# Request: pediatric records of the OpenOximetry Repository (UCSF OpenOx)

Status: sent 25.11.2026, answered 26.11.2026 02:30 by Tyler Law:
"The paper describes the structure of a data set which can contain pediatric
data, however at present no pediatric data has been contributed. Sorry for
that."

What the answer settles: there is no pediatric subset in the repository, and
none has been contributed by the UCSF side — so the pediatric pool for eva
cannot come from OpenOximetry, and the two follow-up questions (a future
release with the OpenOx Clinical Trial cohort, aggregate or per-encounter
pediatric rows) were not answered. The pediatric norm rests on published
material instead (Alahmadi et al., Saudi Med J 2025;46(4):358-363, and the
other pediatric references listed in `nn/README.md`), which gives a bound but
no pool of per-person values.


Addressee: Tyler Law, corresponding author of the OpenOximetry Repository
(OpenOximetry Repository v1.1.1, doi:10.13026/be2e-cn29) - tyler.law@ucsf.edu,
Center for Health Equity in Surgery and Anesthesia, University of California,
San Francisco.

## Subject

Pediatric records in the OpenOximetry Repository: are the OpenOx Clinical Trial
participant data included in a future release?

## Body

Dear Dr. Law,

We have a PhysioNet account with a signed data use agreement and have
downloaded OpenOximetry Repository v1.1.1 (Fong N, Lipnick M, Bickler P,
Feiner J, Law T. Sci Data 12:570, 2025; doi:10.1038/s41597-025-04870-8;
doi:10.13026/be2e-cn29).

Parsing encounter.csv (age_at_encounter) we find 907 encounters, 901 with age,
with ages ranging from 17 to 48 years, and a single participant aged 17; all
237 patients in patient.csv belong to the ucsf-hypoxialab site, i.e. healthy
volunteers in controlled desaturation studies. As far as we can tell, the
pediatric records described in the paper (data from the OpenOx Clinical Trial,
where adult or pediatric patients are enrolled) are not part of version 1.1.1.

That is exactly the part we need, so I have two questions.

1. Will the pediatric cohort from the clinical trial be included in a future
   version of the repository, and if so, roughly when? We are happy to use
   version 1.1.1 as it stands and to switch to the new release once it appears.

2. In the meantime, is any of the following available for healthy children?

   a. Aggregate reference values: baseline pulse-oximeter SpO2 percentiles by
      age band (for example 0-1, 2-5, 6-11, 12-17), with the number of
      participants per band, ideally restricted to samples where the arterial
      SaO2 gold standard was at or above 95 % (before desaturation starts), so
      that the values describe normal saturation rather than the protocol;
   b. or, de-identified per-encounter rows for the pediatric subset only:
      encounter id, age at encounter, sex, site, pulse-oximeter SpO2 and the
      matching arterial SaO2 - with no names, dates of birth, or other
      identifiers, and in line with the data use agreement we signed.

We are building a physiologically grounded simulation of the human body and need
defensible normal ranges for children; published aggregates are the only honest
way to obtain them for that age group, and we will document their source
explicitly.

If it is easier for you to point us at a different route (for example a
summary table in a paper, or a future release), that would be just as welcome.

Everything we derive from the data will be used for scientific research only.
We will not attempt to identify any participant, we will not publish anything
that could identify individuals, and the code that produces the derived
reference ranges will be released in a public repository, as the data use
agreement requires.

I can also share our tooling: we wrote a small C reader for the repository
tables (the standard CSV parsers choke on bloodgas.csv, which repeats column
names), in case it is useful on your side.

Thank you for your time.

Best regards,
Egor Tsyganchuk
