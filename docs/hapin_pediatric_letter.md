# Thank you, and two method questions: HAPIN child measurements

Status: sent, 30.11.2026, 11:23 (MSK). The previous version (26.11.2026, saved in
the mailbox workbench as Drafts · Version 6) was a data request. It is obsolete:
the de-identified trial dataset is open (UNC Dataverse, doi:10.15139/S3/E5YIFW, no
access request needed), so there is nothing left to request. This version
replaced it - it thanks, reports what the open data shows, and asks two
questions whose answers are not in the public files.

Sent from darwin128k@gmail.com to mary.crocker@seattlechildrens.org with a copy
to wcheckl1@jhmi.edu; Message-ID <bdbefcc5-5e53-4a22-a5f3-682312fe3c99@gmail.com>.
Both recipients accepted the message, the copy is found in [Gmail]/Отправленные
(uid 29). The final Send was the owner's click in the workbench panel.

Addressee: Mary E. Crocker, MD, MPH - Division of Pulmonary and Sleep Medicine,
Seattle Children's Hospital / University of Washington - mary.crocker@seattlechildrens.org
(first author of the HAPIN child measurements).

Cc: William Checkley, MD - Division of Pulmonary and Critical Care, Johns Hopkins
Bloomberg School of Public Health - wcheckl1@jhmi.edu (corresponding author of the
paper and PI of the HAPIN trial).

## Subject

Thank you, and two method questions on the HAPIN child measurements

## Body

Dear Dr. Crocker,

I am writing about the HAPIN trial, because I used your paper and your data, and
because two things I could not find in the open files would help me finish a piece
of work I started from your reference ranges.

The paper: "Effects of high altitude on respiratory rate and oxygen saturation
reference values in healthy infants and children younger than 2 years in four
countries" (Crocker ME, Hossen S, Goodman D, et al., Lancet Glob Health
2020;8(3):e362-e73, doi:10.1016/S2214-109X(19)30543-1).

First the thanks, and this is the reason for the letter. The de-identified dataset
of the trial is open (UNC Dataverse, doi:10.15139/S3/E5YIFW), so I did not have to
ask anyone for permission, and I built the child reference ranges in a
physiologically grounded simulation directly from the trial's own rows: 2 990
healthy children from the sea-level Indian sites, ages 0 to 13 months, with the
respiratory rate from the manual 60-second counts and the saturation as the mean of
the three readings.

What I found is worth reporting back, because one of the two bounds does not hold
against the trial's own data. For the age band 12 to 23 months the curve in your
paper gives 96.5 % as the lower bound, while the measured 2.5th percentile of the
children in the open dataset is 96.0 %. The published bound marks 7.9 % of the
healthy children of that band as outside the norm, and the measured one marks
2.1 %. For the first year of life the published 93.5 % is wider than the measured
94.4 % and marks fewer healthy children (0.6 % against 0.9 %), and for the
respiratory rate the published bounds hold. So I took the measured bound for the
saturation of the 12 to 23 month band, and kept the published ones everywhere else.

Two questions, both about the method, and both about things the de-identified file
does not carry:

1. Quality criteria for the saturation readings. In the open dataset the saturation
   of a visit is the mean of three readings taken at 60, 90 and 120 seconds, and the
   low values in it (90 to 95 %) look to me like sensor artefact rather than
   hypoxaemia in a healthy child. The paper appears to have applied quality
   criteria to the readings that the de-identified file does not keep. Which
   criteria were applied - minimum perfusion index or signal quality, rejection of
   readings with motion artefact, and whether a failed reading was dropped so that
   the mean was taken over the two that remained - and what was done with a visit
   where all three readings failed?

2. Altitude correction. The trial measured at four sites, from sea level (India) to
   Puno at about 3 800 m, where the mean saturation is 90.6 % against 98.6 % in
   India. My reference ranges are for sea level, so I take the Indian sites only
   and apply no altitude correction of my own. Is there an altitude correction, or
   the fitted term for one, that the trial used to bring the high-altitude sites
   onto the same scale as the sea-level sites? With it I could check my own numbers
   against yours, and I would rather use your term than invent one.

What I will do with the answers: only the method, nothing patient-level; the code
that derives the reference ranges is published in a public repository. I apply no
device correction of my own beyond what you report, and I take the altitude effect
from the trial's own site data.

If a colleague on the HAPIN team is the right contact for these method questions, I
would be grateful for a pointer.

Thank you for your time.

Best regards,
Egor Tsyganchuk

## Зачем это письмо (заметка для владельца)

- Данные уже открыты, поэтому письма-запроса больше нет: спрашивать нечего.
- Остались два вопроса, которых нет в публичных файлах: критерии качества
  замеров SpO₂ (в файле у визита среднее трёх замеров подряд, без отсева по
  качеству — из-за этого часть низких значений 90–95 % похожа на артефакт
  датчика) и поправка на высоту (Пуно около 3 800 м: среднее насыщение 90,6 %
  против 98,6 % в Индии).
- Если письмо не отправлять — ничего не теряется: норма уже посчитана по
  опубликованным кривым и по собственному пулу, а эти два вопроса уточнили бы
  её, а не изменили бы решение.
- Отправлено 30.11.2026, 11:23 (MSK): SMTP принял, оба адресата в accepted,
  копия в `[Gmail]/Отправленные` (uid 29), Message-ID
  `<bdbefcc5-5e53-4a22-a5f3-682312fe3c99@gmail.com>`. Последний клик «Send» —
  владельца в почтовом workbench.
