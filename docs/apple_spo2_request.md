# Request: aggregated daytime SpO2 for adults 65+ (Apple Heart & Movement Study)

Status: draft, 25.11.2026. The first attempt (to mor@apple.com) bounced:
`550 5.1.6 recipient no longer on server: mor@apple.com`.

New addressee: Calum A. MacRae, MD, PhD - Brigham and Women's Hospital / Harvard
Medical School - cmacrae@bwh.harvard.edu (principal investigator and responsible
party of NCT04198194; corresponding author of the study methods paper, whose
"Data availability" statement points data requests to CAM).

Cc: Angela M. Spillane, study director - amspillane@bwh.harvard.edu.

## Subject

Aggregated daytime SpO2 percentiles by age (65+) from the Apple Heart & Movement Study

## Body

Dear Prof. MacRae,

I am writing to ask for aggregated daytime oxygen saturation (dSpO2) values for
participants aged 65 and older in the Apple Heart & Movement Study.

Reference: Shapiro I, Stein J, MacRae C, O'Reilly M. "Pulse oximetry values from
33,080 participants in the Apple Heart & Movement Study", npj Digital Medicine
6:134 (2023), doi:10.1038/s41746-023-00851-6. That paper states that the
aggregated data can be made available on request from the corresponding author
(M.O.). We wrote to mor@apple.com, but that mailbox no longer accepts mail
(SMTP reply: 550 5.1.6 recipient no longer on server). Since the study's own
methods paper (npj Digital Medicine 7:242, 2024) states that data requests
should be addressed to one of the corresponding authors (CAM), I am writing to
you.

What we are asking for

For participants aged 65 and older, the 2.5th and 97.5th percentiles of dSpO2
(the daytime oxygen saturation metric defined in the paper), broken down by
these age bands:

  * 65-79
  * 80-89
  * 90 and above

Please include the number of participants behind each band, and, if available,
the 25th, 50th and 75th percentiles and the mean for the same bands. If the
cohort is too small in the 90+ band to publish percentiles, an aggregate
summary (range, mean, n) is enough for us.

Why we need it

We are building a physiologically grounded simulation of the human body and its
normal ranges. For adults we already have daytime saturation and daytime
breathing rate references from open sources, but for the 65+ band no open
per-person dataset exists, so published aggregates are the only honest way to
ground that part of the model. We use nothing but aggregate values, and we
apply no device correction of our own: we understand the measurements come from
Apple Watch Series 6 and we take the published device bias into account when
comparing against arterial blood gas data.

What we will do with the data

Only the aggregate percentiles will be used, in an open-source project; no
personal data is involved. The code that derives the reference ranges from the
aggregates will be published in a public repository, as our own data-use
obligations require.

If this request needs to go through the study's review process, or if another
colleague is the right contact for data requests, please let me know and I will
redirect.

Thank you for your time.

Best regards,
Egor Tsyganchuk
