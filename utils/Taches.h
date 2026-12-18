#pragma once
#include <drogon/drogon.h>
#include <memory>
#include <string>
#include <vector>

/**
 * Taches
 * Tâches quotidiennes de la plateforme, lancées 30 secondes après le démarrage de Drogon,
 * puis toutes les 24 heures :
 *  1. rappel 7 jours avant l'expiration d'un abonnement payant
 *  2. expiration des abonnements payants échus (l'entreprise retombe sur le plan gratuit)
 *  3. renouvellement mensuel du plan gratuit, avec relance vers les plans supérieurs
 *  4. rappels de fin de garantie aux clients (30 jours et 7 jours avant)
 *  5. clôture automatique des tickets résolus restés sans réponse du client depuis 7 jours
 * Les rappels sont envoyés le jour exact : si Drogon est éteint ce jour-là, le rappel est manqué.
 */
namespace Taches
{
        using namespace drogon;

        // Exécute les requêtes l'une après l'autre (l'ordre compte : notifier avant de changer l'état)
        inline void executerEnSerie(std::shared_ptr<std::vector<std::string>> requetes, size_t index)
        {
                if (index >= requetes->size())
                {
                        LOG_INFO << "Tâches quotidiennes terminées.";
                        return;
                }
                app().getDbClient()->execSqlAsync(
                    (*requetes)[index],
                    [requetes, index](const orm::Result &r)
                    {
                            if (r.affectedRows() > 0)
                                    LOG_INFO << "Tâche quotidienne " << index + 1 << " : " << r.affectedRows() << " ligne(s).";
                            executerEnSerie(requetes, index + 1);
                    },
                    [requetes, index](const orm::DrogonDbException &e)
                    {
                            LOG_ERROR << "Tâche quotidienne " << index + 1 << " en échec : " << e.base().what();
                            executerEnSerie(requetes, index + 1);
                    });
        }

        inline void lancer()
        {
                LOG_INFO << "Tâches quotidiennes : démarrage.";
                auto requetes = std::make_shared<std::vector<std::string>>();

                // 1) Rappel 7 jours avant la fin d'un abonnement payant (une seule fois par jour)
                requetes->push_back(R"SQL(
INSERT INTO NOTIFICATION (utilisateur_id, entreprise_id, titre, message, type, lien)
SELECT m.utilisateur_id, a.entreprise_id, 'Votre abonnement expire bientôt',
       CONCAT('Le plan ', p.nom, ' expire le ', DATE_FORMAT(a.date_fin, '%d/%m/%Y'),
              '. Renouvelez-le pour conserver vos avantages.'),
       'ABONNEMENT', CONCAT('/entreprise/', a.entreprise_id, '/abonnement')
FROM ABONNEMENT a
JOIN PLAN_ABONNEMENT p ON p.id = a.plan_id
JOIN MEMBRE_ENTREPRISE m ON m.entreprise_id = a.entreprise_id AND m.role = 'ADMIN_ENTREPRISE' AND m.statut = 'ACTIF'
WHERE a.statut = 'ACTIF' AND p.prix > 0 AND a.date_fin = DATE_ADD(CURDATE(), INTERVAL 7 DAY)
  AND NOT EXISTS (SELECT 1 FROM NOTIFICATION n
                  WHERE n.utilisateur_id = m.utilisateur_id AND n.titre = 'Votre abonnement expire bientôt'
                    AND n.lien = CONCAT('/entreprise/', a.entreprise_id, '/abonnement')
                    AND DATE(n.created_at) = CURDATE())
)SQL");

                // 2) Abonnements payants échus : audit, notification, retour au plan gratuit, puis expiration
                requetes->push_back(R"SQL(
INSERT INTO AUDIT_LOG (utilisateur_id, entreprise_id, action, entite, entite_id)
SELECT NULL, a.entreprise_id, 'ABONNEMENT_EXPIRE', 'ABONNEMENT', a.id
FROM ABONNEMENT a JOIN PLAN_ABONNEMENT p ON p.id = a.plan_id
WHERE a.statut = 'ACTIF' AND p.prix > 0 AND a.date_fin < CURDATE()
)SQL");
                requetes->push_back(R"SQL(
INSERT INTO NOTIFICATION (utilisateur_id, entreprise_id, titre, message, type, lien)
SELECT m.utilisateur_id, a.entreprise_id, 'Votre abonnement a expiré',
       CONCAT('Le plan ', p.nom, ' a expiré. Votre entreprise est revenue au plan gratuit. ',
              'Souscrivez à un plan payant pour retrouver vos avantages.'),
       'ABONNEMENT', CONCAT('/entreprise/', a.entreprise_id, '/abonnement')
FROM ABONNEMENT a
JOIN PLAN_ABONNEMENT p ON p.id = a.plan_id
JOIN MEMBRE_ENTREPRISE m ON m.entreprise_id = a.entreprise_id AND m.role = 'ADMIN_ENTREPRISE' AND m.statut = 'ACTIF'
WHERE a.statut = 'ACTIF' AND p.prix > 0 AND a.date_fin < CURDATE()
)SQL");
                requetes->push_back(R"SQL(
INSERT INTO ABONNEMENT (entreprise_id, plan_id, date_debut, date_fin, statut, montant, periode)
SELECT a.entreprise_id, g.id, CURDATE(), DATE_ADD(CURDATE(), INTERVAL g.duree_mois MONTH), 'ACTIF', 0, 'MENSUELLE'
FROM ABONNEMENT a
JOIN PLAN_ABONNEMENT p ON p.id = a.plan_id
JOIN PLAN_ABONNEMENT g ON g.code = 'GRATUIT'
WHERE a.statut = 'ACTIF' AND p.prix > 0 AND a.date_fin < CURDATE()
)SQL");
                requetes->push_back(R"SQL(
UPDATE ABONNEMENT a JOIN PLAN_ABONNEMENT p ON p.id = a.plan_id
SET a.statut = 'EXPIRE'
WHERE a.statut = 'ACTIF' AND p.prix > 0 AND a.date_fin < CURDATE()
)SQL");

                // 3) Plan gratuit échu : relance vers les plans supérieurs, audit, puis renouvellement d'un mois
                requetes->push_back(R"SQL(
INSERT INTO NOTIFICATION (utilisateur_id, entreprise_id, titre, message, type, lien)
SELECT m.utilisateur_id, a.entreprise_id, 'Plan gratuit renouvelé',
       'Votre plan gratuit est renouvelé pour un mois. Passez à un plan supérieur pour agrandir votre équipe.',
       'ABONNEMENT', CONCAT('/entreprise/', a.entreprise_id, '/abonnement')
FROM ABONNEMENT a
JOIN PLAN_ABONNEMENT p ON p.id = a.plan_id
JOIN MEMBRE_ENTREPRISE m ON m.entreprise_id = a.entreprise_id AND m.role = 'ADMIN_ENTREPRISE' AND m.statut = 'ACTIF'
WHERE a.statut = 'ACTIF' AND p.prix = 0 AND a.date_fin < CURDATE()
)SQL");
                requetes->push_back(R"SQL(
INSERT INTO AUDIT_LOG (utilisateur_id, entreprise_id, action, entite, entite_id)
SELECT NULL, a.entreprise_id, 'ABONNEMENT_RENOUVELE', 'ABONNEMENT', a.id
FROM ABONNEMENT a JOIN PLAN_ABONNEMENT p ON p.id = a.plan_id
WHERE a.statut = 'ACTIF' AND p.prix = 0 AND a.date_fin < CURDATE()
)SQL");
                requetes->push_back(R"SQL(
UPDATE ABONNEMENT a JOIN PLAN_ABONNEMENT p ON p.id = a.plan_id
SET a.date_debut = CURDATE(), a.date_fin = DATE_ADD(CURDATE(), INTERVAL p.duree_mois MONTH)
WHERE a.statut = 'ACTIF' AND p.prix = 0 AND a.date_fin < CURDATE()
)SQL");

                // 4) Rappels de fin de garantie (espace client) : 30 jours puis 7 jours avant
                for (int jours : {30, 7})
                {
                        requetes->push_back(R"SQL(
INSERT INTO NOTIFICATION (utilisateur_id, entreprise_id, titre, message, type, lien)
SELECT b.utilisateur_id, NULL, 'Garantie bientôt terminée',
       CONCAT('La garantie de votre ', al.nom_produit, ' expire le ', DATE_FORMAT(g.date_fin, '%d/%m/%Y'), '.'),
       'GARANTIE', CONCAT('/mes-biens/', b.id)
FROM GARANTIE g
JOIN BIEN_CLIENT b ON b.id = g.bien_client_id
JOIN ACQUISITION_LIGNE al ON al.id = b.acquisition_ligne_id
WHERE g.statut = 'ACTIVE' AND b.statut = 'ACTIF'
  AND g.date_fin = DATE_ADD(CURDATE(), INTERVAL )SQL" +
                                            std::to_string(jours) + R"SQL( DAY)
  AND NOT EXISTS (SELECT 1 FROM NOTIFICATION n
                  WHERE n.utilisateur_id = b.utilisateur_id AND n.titre = 'Garantie bientôt terminée'
                    AND n.lien = CONCAT('/mes-biens/', b.id) AND DATE(n.created_at) = CURDATE())
)SQL");
                }

                // 5) Clôture automatique des tickets résolus depuis plus de 7 jours.
                //    Audit, historique et notifications d'abord, puis changement de statut.
                //    L'historique exige un auteur : on y met le client, mais l'action CLOTURE_AUTO s'affiche comme « Système ».
                requetes->push_back(R"SQL(
INSERT INTO AUDIT_LOG (utilisateur_id, entreprise_id, action, entite, entite_id)
SELECT NULL, t.entreprise_id, 'TICKET_CLOTURE_AUTO', 'TICKET', t.id
FROM TICKET t
WHERE t.statut = 'RESOLU' AND t.date_resolution < DATE_SUB(NOW(), INTERVAL 7 DAY)
)SQL");
                requetes->push_back(R"SQL(
INSERT INTO HISTORIQUE_TICKET (ticket_id, utilisateur_id, action, ancien_statut, nouveau_statut, commentaire)
SELECT t.id, t.utilisateur_id, 'CLOTURE_AUTO', 'RESOLU', 'CLOTURE',
       'Clôture automatique : aucune réponse du client sous 7 jours'
FROM TICKET t
WHERE t.statut = 'RESOLU' AND t.date_resolution < DATE_SUB(NOW(), INTERVAL 7 DAY)
)SQL");
                requetes->push_back(R"SQL(
INSERT INTO NOTIFICATION (utilisateur_id, entreprise_id, titre, message, type, lien)
SELECT t.utilisateur_id, NULL, CONCAT('Ticket ', t.reference, ' clôturé'),
       'Votre ticket a été clôturé automatiquement : aucune réponse de votre part sous 7 jours. Si le problème persiste, ouvrez un nouveau ticket.',
       'TICKET_RESOLU', CONCAT('/mes-tickets/', t.id)
FROM TICKET t
WHERE t.statut = 'RESOLU' AND t.date_resolution < DATE_SUB(NOW(), INTERVAL 7 DAY)
)SQL");
                requetes->push_back(R"SQL(
INSERT INTO NOTIFICATION (utilisateur_id, entreprise_id, titre, message, type, lien)
SELECT DISTINCT m.utilisateur_id, t.entreprise_id, CONCAT('Ticket ', t.reference, ' clôturé automatiquement'),
       'Le client n''a pas répondu sous 7 jours : le ticket est clôturé.',
       'TICKET_RESOLU', CONCAT('/entreprise/', t.entreprise_id, '/tickets/', t.id)
FROM TICKET t
JOIN MEMBRE_ENTREPRISE m ON m.entreprise_id = t.entreprise_id AND m.statut = 'ACTIF'
     AND (m.role IN ('ADMIN_ENTREPRISE', 'AGENT_SAV') OR m.id = t.membre_assigne_id)
WHERE t.statut = 'RESOLU' AND t.date_resolution < DATE_SUB(NOW(), INTERVAL 7 DAY)
)SQL");
                requetes->push_back(R"SQL(
UPDATE TICKET SET statut = 'CLOTURE', date_cloture = NOW()
WHERE statut = 'RESOLU' AND date_resolution < DATE_SUB(NOW(), INTERVAL 7 DAY)
)SQL");

                executerEnSerie(requetes, 0);
        }

        // À appeler une fois, quand Drogon démarre
        inline void demarrer()
        {
                auto boucle = app().getLoop();
                boucle->runAfter(30.0, []()
                                 { lancer(); });
                boucle->runEvery(86400.0, []()
                                 { lancer(); });
        }
} // namespace Taches